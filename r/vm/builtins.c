// The core builtins: language, environments, vectors, attributes, apply.
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <unistd.h>
#include "r.h"

Obj *S_names, *S_dim, *S_dimnames, *S_class, *S_levels, *S_dots, *S_value, *S_tmp, *S_function, *S_brace,
    *S_paren, *S_if, *S_for, *S_while, *S_repeat, *S_assign, *S_assign2, *S_eqassign, *S_bracket, *S_bracket2,
    *S_dollar, *S_at, *S_srcref, *S_break, *S_next, *S_return, *S_rowNames, *S_tsp, *S_Generic, *S_Class,
    *S_GenericCallEnv, *S_GenericDefEnv, *S_Method, *S_comment, *S_call, *S_message, *S_minus, *S_plus,
    *S_tilde, *S_dotsym, *S_quote;

extern int R_NoDispatch;
Obj *mk_closure_pub(Obj *fnexpr, Obj *env);

void def_builtin(const char *name, BuiltinFn fn, int kind) {
    env_define(name, mk_builtin(name, fn, kind));
}

int match_args(Obj *call, int argc, Obj **argv, Obj **names, const char **formals, int nf, Obj **out) {
    int used[argc ? argc : 1];
    int dots = -1;
    for (int i = 0; i < nf; i++) { out[i] = NULL; if (!strcmp(formals[i], "...")) dots = i; }
    for (int j = 0; j < argc; j++) used[j] = 0;
    for (int j = 0; j < argc; j++) {
        if (!names || !names[j]) continue;
        for (int i = 0; i < nf; i++)
            if (i != dots && !out[i] && !strcmp(formals[i], names[j]->sym.name)) { out[i] = argv[j]; used[j] = 1; break; }
    }
    for (int j = 0; j < argc; j++) {
        if (!names || !names[j] || used[j]) continue;
        int found = -1;
        size_t n = strlen(names[j]->sym.name);
        for (int i = 0; i < nf && (dots < 0 || i < dots); i++)
            if (!out[i] && !strncmp(formals[i], names[j]->sym.name, n)) { found = i; break; }
        if (found >= 0) { out[found] = argv[j]; used[j] = 1; }
    }
    int fi = 0;
    for (int j = 0; j < argc; j++) {
        if (used[j] || (names && names[j])) continue;
        while (fi < nf && (out[fi] || fi == dots)) { if (fi == dots) break; fi++; }
        if (fi < nf && fi != dots) { out[fi] = argv[j]; used[j] = 1; fi++; }
    }
    int extra = 0;
    for (int j = 0; j < argc; j++) if (!used[j]) extra++;
    if (extra && dots < 0) {
        for (int j = 0; j < argc; j++) if (!used[j]) {
            if (names && names[j]) rerror(call, "unused argument (%s = %s)", names[j]->sym.name, "...");
            rerror(call, "unused argument");
        }
    }
    for (int i = 0; i < nf; i++) if (out[i] == R_Missing) out[i] = NULL;
    return extra;
}

static Obj *arg_or(Obj *a, Obj *def) { return a ? a : def; }
static int lgl_arg(Obj *a, int def) { if (!a) return def; int v = as_lgl1(a); return v == NA_LGL ? def : v; }

// --- language ---
BI(bi_quote) { if (argc != 1) rerror(call, "quote needs one argument"); Obj *a = argv[0]; return a->type == T_PROM ? a->prom.expr : a; }

static Obj *substitute_expr(Obj *e, Obj *env) {
    if (e->type == T_SYM) {
        if (env == R_Global || e == R_Missing) return e;
        Obj *v = env_get(env, e);
        if (!v) return e;
        if (v->type == T_PROM) return v->prom.expr;
        if (v->type == T_DOTS) return e;
        if (v == R_Missing) return e;
        return v;
    }
    if (e->type != T_LANG) return e;
    Obj *r = mk_lang(R_Nil, 0);
    protect(r);
    vec_setlen(r, 0);
    for (int64_t i = 0; i < LEN(e); i++) {
        Obj *a = OBJS(e)[i];
        if (a == S_dots && env != R_Global) {
            Obj *d = env_get(env, S_dots);
            if (d && d->type == T_DOTS) {
                for (int64_t k = 0; k < LEN(d); k++) {
                    Obj *p = OBJS(d)[k];
                    int64_t n = LEN(r);
                    vec_reserve(r, n + 1);
                    r->v.len = n + 1;
                    OBJS(r)[n] = p->type == T_PROM ? p->prom.expr : p;
                    r->v.tags[n] = d->v.tags ? d->v.tags[k] : NULL;
                }
                continue;
            }
        }
        Obj *s = substitute_expr(a, env);
        int64_t n = LEN(r);
        vec_reserve(r, n + 1);
        r->v.len = n + 1;
        OBJS(r)[n] = s;
        r->v.tags[n] = e->v.tags ? e->v.tags[i] : NULL;
    }
    unprotect(1);
    return r;
}

BI(bi_substitute) {
    if (argc < 1) return R_Missing;
    Obj *a = argv[0];
    Obj *expr = a->type == T_PROM ? a->prom.expr : a;
    Obj *e = env;
    if (argc > 1) {
        Obj *ev = force(argv[1]);
        if (ev->type == T_LIST) e = mk_env_from_list(ev, R_Empty);
        else if (ev->type == T_ENV) e = ev;
    }
    return substitute_expr(expr, e);
}

BI(bi_deparse) {
    const char *f[] = {"expr", "width.cutoff", "backtick", "control", "nlines"};
    Obj *a[5];
    MATCH(f, a);
    Obj *x = arg_or(a[0], R_Nil);
    if (x->type == T_CLOS) return deparse_lines(x);
    char *s = deparse_str(x);
    // split at newlines
    Obj *r;
    int n = 1;
    for (char *p = s; *p; p++) if (*p == '\n') n++;
    r = alloc_vec(T_STR, n);
    protect(r);
    char *p = s;
    for (int i = 0; i < n; i++) {
        char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        OBJS(r)[i] = mk_charn(p, (int64_t)len);
        p += len + 1;
    }
    free(s);
    unprotect(1);
    return r;
}

static Obj *eval_env_arg(Obj *ev, Obj *enclos, Obj *call) {
    if (!ev || ev == R_Nil) return enclos;
    if (ev->type == T_ENV) return ev;
    if (ev->type == T_LIST) return mk_env_from_list(ev, enclos);
    if (ev->type == T_INT || ev->type == T_DBL) {
        // sys.frame number: only parent.frame() style use; treat as global
        return R_Global;
    }
    rerror(call, "invalid 'envir' argument of type '%s'", type_name(ev));
}

BI(bi_eval) {
    const char *f[] = {"expr", "envir", "enclos"};
    Obj *a[3];
    MATCH(f, a);
    Obj *enclos = a[2] ? a[2] : env;
    Obj *e = eval_env_arg(a[1], enclos, call);
    protect(e);
    Obj *x = arg_or(a[0], R_Nil);
    Obj *r = R_Nil;
    if (inherits(x, "expression") || (x->type == T_LIST && getattr(x, S_class) == R_Nil && 0)) {
        for (int64_t i = 0; i < LEN(x); i++) r = eval(OBJS(x)[i], e);
    } else r = eval(x, e);
    unprotect(1);
    return r;
}

BI(bi_evalq) {
    Obj *x = argc > 0 ? argv[0] : R_Nil;
    Obj *expr = x->type == T_PROM ? x->prom.expr : x;
    Obj *e = env;
    if (argc > 1) e = eval_env_arg(force(argv[1]), env, call);
    protect(e);
    Obj *r = eval(expr, e);
    unprotect(1);
    return r;
}

BI(bi_local) {
    Obj *x = argc > 0 ? argv[0] : R_Nil;
    Obj *expr = x->type == T_PROM ? x->prom.expr : x;
    Obj *e = argc > 1 ? force(argv[1]) : mk_env(env);
    protect(e);
    Obj *r = eval(expr, e);
    unprotect(1);
    return r;
}

BI(bi_parse) {
    const char *f[] = {"file", "n", "text", "prompt", "keep.source", "srcfile", "encoding"};
    Obj *a[7];
    MATCH(f, a);
    Buf b = {0};
    if (a[2]) {
        Obj *t = as_char_vec(a[2]);
        for (int64_t i = 0; i < LEN(t); i++) { buf_puts(&b, CS(OBJS(t)[i])); buf_puts(&b, "\n"); }
    } else if (a[0]) {
        size_t len;
        char *s = read_file(as_cstr1(a[0]), &len);
        if (!s) rerror(call, "cannot open file '%s'", as_cstr1(a[0]));
        buf_puts(&b, s);
        free(s);
    }
    Obj *exprs = parse_text(b.s ? b.s : "", "<text>", NULL);
    buf_free(&b);
    if (!exprs) rerror(call, "<text>: %s", parse_error_msg);
    protect(exprs);
    setattr(exprs, S_class, mk_str("expression"));
    unprotect(1);
    return exprs;
}

BI(bi_expression) {
    Obj *l = mk_list(argc);
    protect(l);
    for (int i = 0; i < argc; i++) OBJS(l)[i] = argv[i]->type == T_PROM ? argv[i]->prom.expr : argv[i];
    setattr(l, S_class, mk_str("expression"));
    unprotect(1);
    return l;
}

BI(bi_body) {
    Obj *f = argc ? argv[0] : R_Nil;
    if (f->type == T_CLOS) return f->clo.body;
    return R_Nil;
}

BI(bi_formals) {
    Obj *f = argc ? argv[0] : R_Nil;
    if (f->type == T_STR) f = find_fun(mk_sym(CS(OBJS(f)[0])), env);
    if (f->type != T_CLOS) return R_Nil;
    if (LEN(f->clo.formals) == 0) return R_Nil;
    Obj *l = shallow_dup(f->clo.formals);
    for (int64_t i = 0; i < LEN(l); i++) if (OBJS(l)[i] == R_Missing) OBJS(l)[i] = mk_sym("");
    return l;
}

BI(bi_args) { return argc ? argv[0] : R_Nil; }

BI(bi_environment) {
    if (argc == 0 || argv[0] == R_Nil) {
        Ctx *c = fun_ctx(env);
        (void)c;
        return env;
    }
    Obj *f = argv[0];
    if (f->type == T_CLOS) return f->clo.env;
    if (f->type == T_BUILTIN) return R_Nil;
    Obj *e = getattr(f, mk_sym(".Environment"));
    return e;
}

BI(bi_set_environment) {
    Obj *f = argv[0], *e = argv[argc - 1];
    if (f->type != T_CLOS) rerror(call, "replacement object is not an environment");
    Obj *g = shallow_dup(f);
    g->clo.env = e;
    g->clo.code = f->clo.code;
    return g;
}

BI(bi_new_env) {
    const char *f[] = {"hash", "parent", "size"};
    Obj *a[3];
    MATCH(f, a);
    Obj *parent = a[1] ? a[1] : env;
    if (parent->type != T_ENV) rerror(call, "'enclos' must be an environment");
    return mk_env(parent);
}
BI(bi_globalenv) { return R_Global; }
BI(bi_emptyenv) { return R_Empty; }
BI(bi_baseenv) { return R_Base; }
BI(bi_topenv) { return R_Global; }

BI(bi_parent_frame) {
    int n = argc > 0 ? as_int1(argv[0]) : 1;
    Ctx *c = fun_ctx(env);
    Obj *e = env;
    while (n-- > 0) {
        if (!c) return R_Global;
        e = c->sysparent;
        c = fun_ctx(e);
    }
    return e ? e : R_Global;
}

BI(bi_parent_env) {
    Obj *e = argc ? argv[0] : env;
    if (e->type != T_ENV) rerror(call, "argument is not an environment");
    return e->env.parent ? e->env.parent : R_Empty;
}
BI(bi_set_parent_env) {
    Obj *e = argv[0], *p = argv[argc - 1];
    e->env.parent = p;
    return e;
}

BI(bi_sys_call) {
    int which = argc > 0 ? as_int1(argv[0]) : 0;
    Ctx *c = fun_ctx(env);
    if (!c) return R_Nil;
    if (which == 0) return c->call;
    if (which < 0) {
        while (which++ < 0 && c) c = fun_ctx(c->sysparent);
        return c ? c->call : R_Nil;
    }
    // absolute frame number
    Ctx *stack[1024];
    int n = 0;
    for (Ctx *k = ctx_top; k && n < 1024; k = k->prev) if (k->kind == CTX_FUN) stack[n++] = k;
    if (which > n) rerror(call, "not that many frames on the stack");
    return stack[n - which]->call;
}
BI(bi_sys_function) {
    Ctx *c = fun_ctx(env);
    return c ? c->fn : R_Nil;
}

BI(bi_match_call) {
    // match.call(): the current call with arguments named by the formals
    Ctx *c = fun_ctx(env);
    if (!c) rerror(call, "match.call() was called from outside a function");
    Obj *fn = c->fn;
    Obj *ocall = c->call;
    Obj *formals = fn->clo.formals;
    Obj *fnames = getattr(formals, S_names);
    Obj *args = c->promargs;
    int na = (int)LEN(args), nf = (int)LEN(formals);
    Obj *r = mk_lang(OBJS(ocall)[0], 0);
    protect(r);
    vec_setlen(r, 1);
    int used[na ? na : 1];
    memset(used, 0, sizeof(int) * (size_t)(na ? na : 1));
    // for each formal in order, the actual argument that matched it
    for (int i = 0; i < nf; i++) {
        const char *fname = CS(OBJS(fnames)[i]);
        if (!strcmp(fname, "...")) {
            Obj *d = env_get(c->env, S_dots);
            if (d && d->type == T_DOTS)
                for (int64_t k = 0; k < LEN(d); k++) {
                    Obj *p = OBJS(d)[k];
                    int64_t n = LEN(r);
                    vec_reserve(r, n + 1);
                    r->v.len = n + 1;
                    OBJS(r)[n] = p->type == T_PROM ? p->prom.expr : p;
                    r->v.tags[n] = d->v.tags ? d->v.tags[k] : NULL;
                }
            continue;
        }
        Obj *v = env_get(c->env, mk_sym(fname));
        if (!v || v == R_Missing) continue;
        if (v->type == T_PROM && (v->flags & F_ISSUE)) continue;
        int64_t n = LEN(r);
        vec_reserve(r, n + 1);
        r->v.len = n + 1;
        OBJS(r)[n] = v->type == T_PROM ? v->prom.expr : v;
        r->v.tags[n] = mk_sym(fname);
    }
    (void)used;
    unprotect(1);
    return r;
}

BI(bi_match_arg) {
    // match.arg(arg, choices, several.ok = FALSE)
    if (argc < 1) rerror(call, "argument \"arg\" is missing");
    Obj *argp = argv[0];
    Obj *choices = NULL;
    int several = 0;
    for (int i = 1; i < argc; i++) {
        const char *nm = names && names[i] ? names[i]->sym.name : NULL;
        if (nm && !strcmp(nm, "several.ok")) several = as_lgl1(force(argv[i])) == 1;
        else if (!choices) choices = force(argv[i]);
    }
    Obj *arg = force(argp);
    int identical_default = 0;
    if (!choices) {
        // the formal's default in the calling function
        Obj *sym = argp->type == T_PROM ? argp->prom.expr : NULL;
        Ctx *c = fun_ctx(env);
        if (!sym || sym->type != T_SYM || !c) rerror(call, "'arg' must be a symbol when choices are missing");
        Obj *formals = c->fn->clo.formals;
        Obj *fn = getattr(formals, S_names);
        for (int64_t i = 0; i < LEN(formals); i++)
            if (!strcmp(CS(OBJS(fn)[i]), sym->sym.name)) choices = eval(OBJS(formals)[i], env);
        if (!choices) rerror(call, "'arg' must be a formal argument");
        Obj *v = env_get(env, sym);
        if (v && v->type == T_PROM && (v->flags & F_ISSUE)) identical_default = 1;
    }
    protect(choices);
    if (arg == R_Nil || identical_default || r_identical(arg, choices)) { unprotect(1); return mk_strobj(OBJS(choices)[0]); }
    if (arg->type != T_STR) rerror(call, "'arg' must be NULL or a character vector");
    if (LEN(arg) != 1 && !several) rerror(call, "'arg' must be of length 1");
    Obj *r = alloc_vec(T_STR, LEN(arg));
    protect(r);
    for (int64_t k = 0; k < LEN(arg); k++) {
        const char *s = CS(OBJS(arg)[k]);
        int64_t found = -1;
        for (int64_t i = 0; i < LEN(choices); i++) if (!strcmp(CS(OBJS(choices)[i]), s)) { found = i; break; }
        if (found < 0)
            for (int64_t i = 0; i < LEN(choices); i++)
                if (!strncmp(CS(OBJS(choices)[i]), s, strlen(s))) { if (found >= 0) { found = -2; break; } found = i; }
        if (found < 0) {
            Buf b = {0};
            for (int64_t i = 0; i < LEN(choices); i++) buf_printf(&b, "%s\u201c%s\u201d", i ? ", " : "", CS(OBJS(choices)[i]));
            char *m = xstrdup(b.s ? b.s : "");
            buf_free(&b);
            Ctx *c = fun_ctx(env);
            rerror(c ? c->call : call, "'arg' should be one of %s", m);
        }
        OBJS(r)[k] = OBJS(choices)[found];
    }
    unprotect(2);
    return r;
}

static int promise_missing(Obj *v, int depth) {
    if (!v || v == R_Missing) return 1;
    if (v->type == T_PROM) {
        if (v->flags & F_ISSUE) return 1;
        Obj *e = v->prom.expr;
        if (e->type == T_SYM && v->prom.env && !v->prom.value && depth < 50) {
            Obj *u = env_get(v->prom.env, e);
            if (u && (u == R_Missing || (u->type == T_PROM && promise_missing(u, depth + 1)))) return 1;
        }
    }
    return 0;
}

BI(bi_missing) {
    if (argc != 1) rerror(call, "'missing' needs one argument");
    Obj *a = argv[0];
    Obj *sym = a->type == T_PROM ? a->prom.expr : a;
    if (sym->type != T_SYM) rerror(call, "invalid use of 'missing'");
    if (sym == S_dots) {
        Obj *d = env_get(env, S_dots);
        return mk_lgl(!d || d->type != T_DOTS || LEN(d) == 0);
    }
    Obj *v = env_get(env, sym);
    if (!v) rerror(call, "'missing' can only be used for arguments");
    return mk_lgl(promise_missing(v, 0));
}

BI(bi_nargs) {
    Ctx *c = fun_ctx(env);
    if (!c) return mk_int(0);
    int n = 0;
    for (int64_t i = 0; i < LEN(c->promargs); i++) if (OBJS(c->promargs)[i] != R_Missing) n++;
    return mk_int(n);
}

BI(bi_on_exit) {
    Obj *expr = R_Nil;
    int add = 0, after = 1;
    for (int i = 0; i < argc; i++) {
        const char *nm = names && names[i] ? names[i]->sym.name : NULL;
        if (nm && !strcmp(nm, "add")) add = as_lgl1(force(argv[i])) == 1;
        else if (nm && !strcmp(nm, "after")) after = as_lgl1(force(argv[i])) == 1;
        else if (i == 0 || (nm && !strcmp(nm, "expr"))) expr = argv[i]->type == T_PROM ? argv[i]->prom.expr : argv[i];
        else if (i == 1) add = as_lgl1(force(argv[i])) == 1;
    }
    Ctx *c = fun_ctx(env);
    if (!c) return R_Nil;
    if (!add || !c->onexit) c->onexit = mk_list(0);
    if (expr != R_Nil) {
        Obj *l = c->onexit;
        int64_t n = LEN(l);
        vec_reserve(l, n + 1);
        l->v.len = n + 1;
        if (after) OBJS(l)[n] = expr;
        else { memmove(&OBJS(l)[1], &OBJS(l)[0], sizeof(Obj *) * (size_t)n); OBJS(l)[0] = expr; }
    }
    R_Visible = 0;
    return R_Nil;
}

BI(bi_Recall) {
    Ctx *c = fun_ctx(env);
    if (!c) rerror(call, "Recall called from outside a closure");
    return apply_fn(c->fn, c->call, argc, argv, names, c->callenv);
}

BI(bi_do_call) {
    const char *f[] = {"what", "args", "quote", "envir"};
    Obj *a[4];
    MATCH(f, a);
    Obj *fn = a[0];
    Obj *e = a[3] ? a[3] : env;
    if (fn->type == T_STR) fn = find_fun(mk_sym(CS(OBJS(fn)[0])), e);
    if (!is_function(fn)) rerror(call, "'what' must be a function or character string");
    Obj *args = a[1] ? a[1] : mk_list(0);
    if (args->type != T_LIST) { args = coerce_vec(args, T_LIST); }
    protect(args);
    int n = (int)LEN(args);
    Obj *nm = getattr(args, S_names);
    Obj **av = xmalloc(sizeof(Obj *) * (size_t)(n ? n : 1));
    Obj **an = xmalloc(sizeof(Obj *) * (size_t)(n ? n : 1));
    for (int i = 0; i < n; i++) {
        av[i] = OBJS(args)[i];
        an[i] = nm != R_Nil && CS(OBJS(nm)[i])[0] ? mk_sym(CS(OBJS(nm)[i])) : NULL;
    }
    Obj *fcall = mk_lang(a[0]->type == T_STR ? mk_sym(CS(OBJS(a[0])[0])) : fn->type == T_BUILTIN ? mk_sym(fn->bi.name) : fn, n);
    protect(fcall);
    for (int i = 0; i < n; i++) { OBJS(fcall)[i + 1] = av[i]; fcall->v.tags[i + 1] = an[i]; }
    Obj *r;
    if (fn->type == T_BUILTIN && (fn->bi.kind & 15) == BI_SPECIAL) r = fn->bi.fn(fcall, n, av, an, e);
    else r = apply_fn(fn, fcall, n, av, an, e);
    free(av);
    free(an);
    unprotect(2);
    return r;
}

BI(bi_invisible) { R_Visible = 0; return argc ? argv[0] : R_Nil; }
BI(bi_identity) { return argc ? argv[0] : R_Nil; }
BI(bi_force) { return argc ? argv[0] : R_Nil; }

BI(bi_assign) {
    const char *f[] = {"x", "value", "pos", "envir", "inherits", "immediate"};
    Obj *a[6];
    MATCH(f, a);
    Obj *e = a[3] ? a[3] : env;
    if (a[2] && a[2]->type == T_ENV) e = a[2];
    if (e->type != T_ENV) rerror(call, "invalid 'envir' argument");
    Obj *v = arg_or(a[1], R_Nil);
    v->named = 2;
    Obj *sym = mk_sym(as_cstr1(a[0]));
    if (lgl_arg(a[4], 0)) {
        Obj *where = NULL;
        if (env_lookup(e, sym, &where) && where != R_Base) e = where;
    }
    env_set(e, sym, v);
    R_Visible = 0;
    return v;
}

static Obj *get_impl(Obj *call, int argc, Obj **argv, Obj **names, Obj *env, int get0) {
    const char *f[] = {"x", "pos", "envir", "mode", "inherits", "ifnotfound"};
    Obj *a[6];
    MATCH(f, a);
    Obj *e = a[2] ? a[2] : a[1] && a[1]->type == T_ENV ? a[1] : env;
    Obj *sym = mk_sym(as_cstr1(a[0]));
    int inh = lgl_arg(a[4], 1);
    const char *mode = a[3] ? as_cstr1(a[3]) : "any";
    Obj *v = NULL;
    if (!strcmp(mode, "function")) v = inh ? find_fun_opt(sym, e) : env_get(e, sym);
    else v = inh ? env_lookup(e, sym, NULL) : env_get(e, sym);
    if (!v) {
        if (get0) return a[5] ? a[5] : R_Nil;
        rerror(call, "object '%s' not found", sym->sym.name);
    }
    return force(v);
}
BI(bi_get) { return get_impl(call, argc, argv, names, env, 0); }
BI(bi_get0) { return get_impl(call, argc, argv, names, env, 1); }

BI(bi_mget) {
    Obj *x = argv[0];
    Obj *e = argc > 1 ? argv[1] : env;
    Obj *r = mk_list(LEN(x));
    protect(r);
    for (int64_t i = 0; i < LEN(x); i++) {
        Obj *v = env_lookup(e, mk_sym(CS(OBJS(x)[i])), NULL);
        OBJS(r)[i] = v ? force(v) : R_Nil;
    }
    setattr(r, S_names, x);
    unprotect(1);
    return r;
}

BI(bi_exists) {
    const char *f[] = {"x", "where", "envir", "frame", "mode", "inherits"};
    Obj *a[6];
    MATCH(f, a);
    Obj *e = a[2] ? a[2] : a[1] && a[1]->type == T_ENV ? a[1] : env;
    Obj *sym = mk_sym(as_cstr1(a[0]));
    int inh = lgl_arg(a[5], 1);
    const char *mode = a[4] ? as_cstr1(a[4]) : "any";
    if (!strcmp(mode, "function")) return mk_lgl((inh ? find_fun_opt(sym, e) : env_get(e, sym)) != NULL);
    return mk_lgl((inh ? env_lookup(e, sym, NULL) : env_get(e, sym)) != NULL);
}

BI(bi_rm) {
    Obj *e = env;
    for (int i = 0; i < argc; i++) {
        const char *nm = names && names[i] ? names[i]->sym.name : NULL;
        if (nm && !strcmp(nm, "envir")) e = force(argv[i]);
    }
    for (int i = 0; i < argc; i++) {
        const char *nm = names && names[i] ? names[i]->sym.name : NULL;
        if (nm && !strcmp(nm, "envir")) continue;
        if (nm && !strcmp(nm, "list")) {
            Obj *l = force(argv[i]);
            for (int64_t k = 0; k < LEN(l); k++) env_remove(e, mk_sym(CS(OBJS(l)[k])));
            continue;
        }
        Obj *x = argv[i]->type == T_PROM ? argv[i]->prom.expr : argv[i];
        if (x->type == T_SYM) env_remove(e, x);
        else if (x->type == T_STR) env_remove(e, mk_sym(CS(OBJS(x)[0])));
    }
    R_Visible = 0;
    return R_Nil;
}

static int cmp_cstr(const void *a, const void *b) {
    return strcmp(CS(*(Obj *const *)a), CS(*(Obj *const *)b));
}

BI(bi_ls) {
    const char *f[] = {"name", "pos", "envir", "all.names", "pattern", "sorted"};
    Obj *a[6];
    MATCH(f, a);
    Obj *e = a[2] ? a[2] : a[0] && a[0]->type == T_ENV ? a[0] : env;
    int all = lgl_arg(a[3], 0);
    Obj *r = alloc_vec(T_STR, 0);
    protect(r);
    for (int i = 0; i < e->env.cap; i++) {
        Obj *k = e->env.keys[i];
        if (!k) continue;
        if (!all && k->sym.name[0] == '.') continue;
        int64_t n = LEN(r);
        vec_reserve(r, n + 1);
        r->v.len = n + 1;
        OBJS(r)[n] = mk_char(k->sym.name);
    }
    qsort(r->v.data, (size_t)LEN(r), sizeof(Obj *), cmp_cstr);
    unprotect(1);
    return r;
}

BI(bi_environmentName) {
    Obj *e = argv[0];
    if (e == R_Global) return mk_str("R_GlobalEnv");
    if (e == R_Base) return mk_str("base");
    if (e == R_Empty) return mk_str("R_EmptyEnv");
    return mk_str("");
}

BI(bi_sys_time) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    Obj *r = mk_dbl((double)ts.tv_sec + ts.tv_nsec / 1e9);
    protect(r);
    Obj *cls = alloc_vec(T_STR, 2);
    OBJS(cls)[0] = mk_char("POSIXct");
    OBJS(cls)[1] = mk_char("POSIXt");
    setattr(r, S_class, cls);
    unprotect(1);
    return r;
}

BI(bi_proc_time) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    double t = (double)ts.tv_sec + ts.tv_nsec / 1e9;
    Obj *r = alloc_vec(T_DBL, 3);
    DBLS(r)[0] = (double)clock() / CLOCKS_PER_SEC;
    DBLS(r)[1] = 0;
    DBLS(r)[2] = t;
    protect(r);
    Obj *nm = alloc_vec(T_STR, 3);
    OBJS(nm)[0] = mk_char("user.self");
    OBJS(nm)[1] = mk_char("sys.self");
    OBJS(nm)[2] = mk_char("elapsed");
    setattr(r, S_names, nm);
    setattr(r, S_class, mk_str("proc_time"));
    unprotect(1);
    return r;
}

BI(bi_Sys_sleep) {
    double s = as_dbl1(argv[0]);
    if (s > 0) usleep((useconds_t)(s * 1e6));
    R_Visible = 0;
    return R_Nil;
}

BI(bi_Sys_getenv) {
    if (argc == 0) return alloc_vec(T_STR, 0);
    Obj *x = as_char_vec(argv[0]);
    const char *unset = "";
    if (argc > 1) unset = as_cstr1(argv[1]);
    Obj *r = alloc_vec(T_STR, LEN(x));
    protect(r);
    for (int64_t i = 0; i < LEN(x); i++) {
        const char *v = getenv(CS(OBJS(x)[i]));
        OBJS(r)[i] = mk_char(v ? v : unset);
    }
    unprotect(1);
    return r;
}

BI(bi_Sys_setenv) {
    for (int i = 0; i < argc; i++)
        if (names && names[i]) setenv(names[i]->sym.name, as_cstr1(argv[i]), 1);
    R_Visible = 0;
    return mk_lgl(1);
}

// --- types and tests ---
BI(bi_typeof) { return mk_str(type_name(argv[0])); }
BI(bi_mode) {
    Obj *x = argv[0];
    switch (x->type) {
    case T_INT: case T_DBL: return mk_str("numeric");
    case T_CLOS: case T_BUILTIN: return mk_str("function");
    case T_SYM: return mk_str("name");
    case T_LANG: return mk_str("call");
    default: return mk_str(type_name(x));
    }
}
BI(bi_class) {
    Obj *x = argv[0];
    Obj *c = get_class(x);
    if (c != R_Nil) return c;
    Obj *dim = getattr(x, S_dim);
    if (dim != R_Nil) {
        if (LEN(dim) == 2) {
            Obj *r = alloc_vec(T_STR, 2);
            OBJS(r)[0] = mk_char("matrix");
            OBJS(r)[1] = mk_char("array");
            return r;
        }
        return mk_str("array");
    }
    switch (x->type) {
    case T_INT: return mk_str("integer");
    case T_DBL: return mk_str("numeric");
    case T_CLOS: case T_BUILTIN: return mk_str("function");
    case T_SYM: return mk_str("name");
    case T_LANG: {
        Obj *f = OBJS(x)[0];
        if (f == S_if) return mk_str("if");
        if (f == S_for) return mk_str("for");
        if (f == S_assign || f == S_eqassign) return mk_str("<-");
        if (f == S_brace) return mk_str("{");
        if (f == S_paren) return mk_str("(");
        return mk_str("call");
    }
    default: return mk_str(type_name(x));
    }
}
BI(bi_oldClass) { return get_class(argv[0]); }
BI(bi_set_class) {
    Obj *x = maybe_dup(argv[0]);
    Obj *v = argv[argc - 1];
    if (v != R_Nil && v->type != T_STR) rerror(call, "attempt to set invalid 'class' attribute");
    if (v != R_Nil && LEN(v) == 1 && x->attr == NULL) {
        const char *c = CS(OBJS(v)[0]);
        if ((!strcmp(c, "numeric") && x->type == T_DBL) || (!strcmp(c, "integer") && x->type == T_INT) ||
            (!strcmp(c, "character") && x->type == T_STR) || (!strcmp(c, "list") && x->type == T_LIST)) return x;
        if (!strcmp(c, "numeric")) return coerce_vec(x, T_DBL);
    }
    setattr(x, S_class, v);
    return x;
}
BI(bi_unclass) {
    Obj *x = argv[0];
    if (get_class(x) == R_Nil) return x;
    x = shallow_dup(x);
    setattr(x, S_class, R_Nil);
    return x;
}
BI(bi_inherits) {
    const char *f[] = {"x", "what", "which"};
    Obj *a[3];
    MATCH(f, a);
    Obj *cls = implicit_class(a[0]);
    Obj *w = a[1];
    int which = lgl_arg(a[2], 0);
    if (which) {
        Obj *r = alloc_vec(T_INT, LEN(w));
        for (int64_t k = 0; k < LEN(w); k++) {
            INTS(r)[k] = 0;
            for (int64_t i = 0; i < LEN(cls); i++) if (!strcmp(CS(OBJS(cls)[i]), CS(OBJS(w)[k]))) { INTS(r)[k] = (int)i + 1; break; }
        }
        return r;
    }
    for (int64_t k = 0; k < LEN(w); k++)
        for (int64_t i = 0; i < LEN(cls); i++) if (!strcmp(CS(OBJS(cls)[i]), CS(OBJS(w)[k]))) return mk_lgl(1);
    return mk_lgl(0);
}

#define IS_BI(name, cond) BI(name) { Obj *x = argv[0]; (void)x; return mk_lgl(cond); }
IS_BI(bi_is_null, x == R_Nil)
IS_BI(bi_is_numeric, (x->type == T_INT || x->type == T_DBL) && !inherits(x, "factor"))
IS_BI(bi_is_character, x->type == T_STR)
IS_BI(bi_is_logical, x->type == T_LGL)
IS_BI(bi_is_integer, x->type == T_INT)
IS_BI(bi_is_double, x->type == T_DBL)
IS_BI(bi_is_list, x->type == T_LIST || x->type == T_DOTS)
IS_BI(bi_is_function, x->type == T_CLOS || x->type == T_BUILTIN)
IS_BI(bi_is_environment, x->type == T_ENV)
IS_BI(bi_is_factor, inherits(x, "factor"))
IS_BI(bi_is_symbol, x->type == T_SYM)
IS_BI(bi_is_call, x->type == T_LANG)
IS_BI(bi_is_atomic, is_atomic(x))
IS_BI(bi_is_primitive, x->type == T_BUILTIN)
IS_BI(bi_is_language, x->type == T_LANG || x->type == T_SYM)
IS_BI(bi_is_matrix, getattr(x, S_dim) != R_Nil && LEN(getattr(x, S_dim)) == 2)
IS_BI(bi_is_array, getattr(x, S_dim) != R_Nil)
IS_BI(bi_is_data_frame, inherits(x, "data.frame"))
IS_BI(bi_is_object, get_class(x) != R_Nil)

BI(bi_is_vector) {
    Obj *x = argv[0];
    const char *mode = argc > 1 ? as_cstr1(argv[1]) : "any";
    if (!is_vector_type(x->type)) return mk_lgl(0);
    // only names allowed as attributes
    if (x->attr) for (int64_t i = 0; i < LEN(x->attr); i += 2) if (OBJS(x->attr)[i] != S_names) return mk_lgl(0);
    if (!strcmp(mode, "any")) return mk_lgl(1);
    if (!strcmp(mode, "numeric")) return mk_lgl(x->type == T_INT || x->type == T_DBL);
    if (!strcmp(mode, "list")) return mk_lgl(x->type == T_LIST);
    return mk_lgl(!strcmp(mode, type_name(x)));
}

static Obj *na_test(Obj *x, int kind, Obj *call) {
    // kind 0: is.na, 1: is.nan, 2: is.finite, 3: is.infinite
    int64_t n = r_length(x);
    if (!is_vector_type(x->type) && x->type != T_NULL) {
        if (kind == 0) { rwarning(call, "is.na() applied to non-(list or vector) of type '%s'", type_name(x)); return mk_lgl(0); }
        return mk_lgl(0);
    }
    Obj *r = alloc_vec(T_LGL, n);
    protect(r);
    for (int64_t i = 0; i < n; i++) {
        int v = 0;
        switch (x->type) {
        case T_LGL: case T_INT: v = kind == 0 ? INTS(x)[i] == NA_INT : kind == 2 ? INTS(x)[i] != NA_INT : 0; break;
        case T_DBL: {
            double d = DBLS(x)[i];
            v = kind == 0 ? isnan(d) : kind == 1 ? isnan(d) && !r_isna(d) : kind == 2 ? isfinite(d) : isinf(d);
            break;
        }
        case T_STR: v = kind == 0 ? OBJS(x)[i] == R_NaString : 0; break;
        case T_LIST: {
            Obj *e = OBJS(x)[i];
            v = kind == 0 && is_atomic(e) && LEN(e) == 1 && LGLS(na_test(e, 0, call))[0];
            break;
        }
        default: break;
        }
        LGLS(r)[i] = v;
    }
    Obj *nm = getattr(x, S_names);
    if (nm != R_Nil) setattr(r, S_names, nm);
    Obj *dim = getattr(x, S_dim);
    if (dim != R_Nil) { setattr(r, S_dim, dim); setattr(r, S_dimnames, getattr(x, S_dimnames)); }
    unprotect(1);
    return r;
}
BI(bi_is_na) { return na_test(argv[0], 0, call); }
BI(bi_is_nan) { return na_test(argv[0], 1, call); }
BI(bi_is_finite) { return na_test(argv[0], 2, call); }
BI(bi_is_infinite) { return na_test(argv[0], 3, call); }
BI(bi_anyNA) {
    Obj *r = na_test(argv[0], 0, call);
    for (int64_t i = 0; i < LEN(r); i++) if (LGLS(r)[i]) return mk_lgl(1);
    return mk_lgl(0);
}

static Obj *as_type(Obj *x, Type t, Obj *call) {
    if (x->type == t && !x->attr) return x;
    if (t == T_LIST) {
        if (x->type == T_LIST) {
            // keep names only
            Obj *r = shallow_dup(x);
            Obj *nm = getattr(x, S_names);
            r->attr = NULL;
            if (nm != R_Nil) setattr(r, S_names, nm);
            return r;
        }
        if (x->type == T_ENV) {
            Obj *r = mk_list(0);
            protect(r);
            Obj *nm = alloc_vec(T_STR, 0);
            protect(nm);
            for (int i = 0; i < x->env.cap; i++) if (x->env.keys[i]) {
                int64_t n = LEN(r);
                vec_setlen(r, n + 1);
                vec_setlen(nm, n + 1);
                OBJS(r)[n] = force(x->env.vals[i]);
                OBJS(nm)[n] = mk_char(x->env.keys[i]->sym.name);
            }
            setattr(r, S_names, nm);
            unprotect(2);
            return r;
        }
        Obj *r = coerce_vec(x, T_LIST);
        if (inherits(x, "factor")) {
            protect(r);
            for (int64_t i = 0; i < LEN(r); i++) {
                Obj *e = vec_elt(x, i);
                protect(e);
                setattr(e, S_levels, getattr(x, S_levels));
                setattr(e, S_class, getattr(x, S_class));
                OBJS(r)[i] = e;
                unprotect(1);
            }
            unprotect(1);
        }
        return r;
    }
    if (x->type == T_LIST) {
        for (int64_t i = 0; i < LEN(x); i++) {
            Obj *e = OBJS(x)[i];
            if (!is_atomic(e) || LEN(e) != 1) {
                if (t == T_STR) break;
                rerror(call, "'list' object cannot be coerced to type '%s'", t == T_DBL ? "double" : t == T_INT ? "integer" : "logical");
            }
        }
    }
    if (inherits(x, "factor") && t != T_STR) {
        Obj *r = alloc_vec(T_INT, LEN(x));
        memcpy(r->v.data, x->v.data, 4 * (size_t)LEN(x));
        if (t == T_INT) return r;
        protect(r);
        Obj *d = coerce_vec(r, t);
        unprotect(1);
        return d;
    }
    Obj *r = coerce_vec(x, t);
    if (r == x) r = shallow_dup(x);
    r->attr = NULL;
    return r;
}
BI(bi_as_numeric) { return as_type(argc ? argv[0] : R_Nil, T_DBL, call); }
BI(bi_as_integer) { return as_type(argc ? argv[0] : R_Nil, T_INT, call); }
BI(bi_as_logical) { return as_type(argc ? argv[0] : R_Nil, T_LGL, call); }
BI(bi_as_character) {
    Obj *x = argc ? argv[0] : R_Nil;
    if (x->type == T_SYM) return mk_str(x->sym.name);
    if (x->type == T_LANG) {
        Obj *r = alloc_vec(T_STR, LEN(x));
        protect(r);
        for (int64_t i = 0; i < LEN(x); i++) {
            Obj *e = OBJS(x)[i];
            if (e->type == T_SYM) OBJS(r)[i] = mk_char(e->sym.name);
            else { char *d = deparse_str(e); OBJS(r)[i] = mk_char(d); free(d); }
        }
        unprotect(1);
        return r;
    }
    return as_type(x, T_STR, call);
}
BI(bi_as_list) { return as_type(argc ? argv[0] : R_Nil, T_LIST, call); }
BI(bi_as_vector) {
    const char *f[] = {"x", "mode"};
    Obj *a[2];
    MATCH(f, a);
    Obj *x = a[0];
    const char *mode = a[1] ? as_cstr1(a[1]) : "any";
    if (!strcmp(mode, "list")) return as_type(x, T_LIST, call);
    if (!strcmp(mode, "character")) return as_type(x, T_STR, call);
    if (!strcmp(mode, "numeric") || !strcmp(mode, "double")) return as_type(x, T_DBL, call);
    if (!strcmp(mode, "integer")) return as_type(x, T_INT, call);
    if (!strcmp(mode, "logical")) return as_type(x, T_LGL, call);
    if (inherits(x, "factor")) return as_type(x, T_STR, call);
    if (x->type == T_LIST) {
        Obj *r = shallow_dup(x);
        Obj *nm = getattr(x, S_names);
        r->attr = NULL;
        if (nm != R_Nil) setattr(r, S_names, nm);
        return r;
    }
    if (!x->attr) return x;
    Obj *r = shallow_dup(x);
    r->attr = NULL;
    return r;
}
BI(bi_as_function) { return argv[0]; }
BI(bi_as_environment) {
    Obj *x = argv[0];
    if (x->type == T_ENV) return x;
    if (x->type == T_LIST) return mk_env_from_list(x, R_Empty);
    if (is_numeric(x)) return as_int1(x) == 1 ? R_Global : R_Base;
    rerror(call, "invalid object for 'as.environment'");
}
BI(bi_as_name) { return mk_sym(as_cstr1(argv[0])); }
BI(bi_as_call) {
    Obj *x = argv[0];
    if (x->type == T_LANG) return x;
    Obj *nm = getattr(x, S_names);
    Obj *c = mk_lang(OBJS(x)[0], (int)LEN(x) - 1);
    for (int64_t i = 1; i < LEN(x); i++) {
        OBJS(c)[i] = OBJS(x)[i];
        if (nm != R_Nil && CS(OBJS(nm)[i])[0]) c->v.tags[i] = mk_sym(CS(OBJS(nm)[i]));
    }
    return c;
}
BI(bi_call) {
    if (argc < 1) rerror(call, "first argument must be a character string");
    Obj *c = mk_lang(mk_sym(as_cstr1(argv[0])), argc - 1);
    for (int i = 1; i < argc; i++) { OBJS(c)[i] = argv[i]; c->v.tags[i] = names ? names[i] : NULL; }
    return c;
}

// --- vectors ---
BI(bi_c) { return do_c(argc, argv, names, call); }

BI(bi_vector) {
    const char *f[] = {"mode", "length"};
    Obj *a[2];
    MATCH(f, a);
    const char *mode = a[0] ? as_cstr1(a[0]) : "logical";
    int64_t n = a[1] ? (int64_t)as_dbl1(a[1]) : 0;
    Type t = !strcmp(mode, "list") ? T_LIST : !strcmp(mode, "character") ? T_STR : !strcmp(mode, "numeric") || !strcmp(mode, "double") ? T_DBL
           : !strcmp(mode, "integer") ? T_INT : T_LGL;
    return alloc_vec(t, n);
}
static Obj *make_vec(Type t, int argc, Obj **argv) {
    int64_t n = argc ? (int64_t)as_dbl1(argv[0]) : 0;
    if (n < 0) rerror(R_Nil, "invalid 'length' argument");
    return alloc_vec(t, n);
}
BI(bi_logical) { return make_vec(T_LGL, argc, argv); }
BI(bi_integer) { return make_vec(T_INT, argc, argv); }
BI(bi_numeric) { return make_vec(T_DBL, argc, argv); }
BI(bi_character) { return make_vec(T_STR, argc, argv); }

BI(bi_list) {
    Obj *l = mk_list(argc);
    protect(l);
    int any = 0;
    for (int i = 0; i < argc; i++) {
        OBJS(l)[i] = argv[i] == R_Missing ? R_Nil : argv[i];
        argv[i]->named = 2;
        if (names && names[i]) any = 1;
    }
    if (any) {
        Obj *nm = alloc_vec(T_STR, argc);
        for (int i = 0; i < argc; i++) OBJS(nm)[i] = names[i] ? mk_char(names[i]->sym.name) : R_BlankString;
        setattr(l, S_names, nm);
    }
    unprotect(1);
    return l;
}

BI(bi_length) {
    Obj *x = argv[0];
    if (x->type == T_ENV) return mk_int(x->env.n);
    int64_t n = r_length(x);
    return n > INT32_MAX ? mk_dbl((double)n) : mk_int((int)n);
}
BI(bi_set_length) {
    Obj *x = argv[0];
    int64_t n = (int64_t)as_dbl1(argv[argc - 1]);
    if (x == R_Nil) return n ? alloc_vec(T_LGL, n) : R_Nil;
    if (!is_vector_type(x->type)) rerror(call, "invalid argument");
    Obj *r = shallow_dup(x);
    protect(r);
    int64_t old = LEN(r);
    Obj *nm = getattr(x, S_names);
    r->attr = NULL;
    vec_setlen(r, n);
    if (nm != R_Nil) {
        Obj *nn = alloc_vec(T_STR, n);
        for (int64_t i = 0; i < n; i++) OBJS(nn)[i] = i < old ? OBJS(nm)[i] : R_BlankString;
        setattr(r, S_names, nn);
    }
    unprotect(1);
    return r;
}

BI(bi_names) {
    Obj *x = argv[0];
    if (x->type == T_ENV) {
        Obj *a[] = {x};
        (void)a;
        Obj *r = alloc_vec(T_STR, 0);
        protect(r);
        for (int i = 0; i < x->env.cap; i++) if (x->env.keys[i]) {
            int64_t n = LEN(r);
            vec_setlen(r, n + 1);
            OBJS(r)[n] = mk_char(x->env.keys[i]->sym.name);
        }
        qsort(r->v.data, (size_t)LEN(r), sizeof(Obj *), cmp_cstr);
        unprotect(1);
        return r;
    }
    return get_names(x);
}
BI(bi_set_names) {
    Obj *x = argv[0];
    Obj *v = argv[argc - 1];
    if (x == R_Nil) return R_Nil;
    x = maybe_dup(x);
    protect(x);
    if (x->type == T_LANG) {
        Obj *s = as_char_vec(v);
        for (int64_t i = 0; i < LEN(x); i++)
            x->v.tags[i] = i < LEN(s) && CS(OBJS(s)[i])[0] ? mk_sym(CS(OBJS(s)[i])) : NULL;
        unprotect(1);
        return x;
    }
    if (v == R_Nil) { setattr(x, S_names, R_Nil); unprotect(1); return x; }
    Obj *s = coerce_vec(v, T_STR);
    if (inherits(v, "factor")) s = as_char_vec(v);
    protect(s);
    int64_t n = r_length(x);
    if (LEN(s) > n) rerror(call, "'names' attribute [%lld] must be the same length as the vector [%lld]", (long long)LEN(s), (long long)n);
    Obj *nm = alloc_vec(T_STR, n);
    for (int64_t i = 0; i < n; i++) OBJS(nm)[i] = i < LEN(s) ? OBJS(s)[i] : R_NaString;
    nm->attr = NULL;
    Obj *dim = getattr(x, S_dim);
    if (dim != R_Nil && LEN(dim) == 1) {
        Obj *dn = mk_list(1);
        OBJS(dn)[0] = nm;
        setattr(x, S_dimnames, dn);
    } else setattr(x, S_names, nm);
    unprotect(2);
    return x;
}

BI(bi_attr) {
    const char *f[] = {"x", "which", "exact"};
    Obj *a[3];
    MATCH(f, a);
    const char *w = as_cstr1(a[1]);
    if (!strcmp(w, "names")) return get_names(a[0]);
    Obj *v = getattr(a[0], mk_sym(w));
    if (v == R_Nil && !lgl_arg(a[2], 0) && a[0]->attr) {
        Obj *at = a[0]->attr;
        Obj *found = R_Nil;
        int cnt = 0;
        for (int64_t i = 0; i < LEN(at); i += 2)
            if (!strncmp(OBJS(at)[i]->sym.name, w, strlen(w))) { found = OBJS(at)[i + 1]; cnt++; }
        if (cnt == 1) v = found;
    }
    return v;
}
BI(bi_set_attr) {
    Obj *x = maybe_dup(argv[0]);
    protect(x);
    const char *w = as_cstr1(argv[1]);
    Obj *v = argv[argc - 1];
    if (!strcmp(w, "names")) {
        Obj *av[2] = {x, v};
        Obj *r = bi_set_names(call, 2, av, NULL, env);
        unprotect(1);
        return r;
    }
    if (!strcmp(w, "dim") && v != R_Nil) v = coerce_vec(v, T_INT);
    setattr(x, mk_sym(w), v);
    unprotect(1);
    return x;
}
BI(bi_attributes) {
    Obj *x = argv[0];
    if (!x->attr || LEN(x->attr) == 0) {
        if (x->type == T_LANG) { Obj *nm = get_names(x); if (nm != R_Nil) { const char *n[] = {"names"}; return mk_named_list(1, n, &nm); } }
        return R_Nil;
    }
    int64_t n = LEN(x->attr) / 2;
    Obj *l = mk_list(n);
    protect(l);
    Obj *nm = alloc_vec(T_STR, n);
    setattr(l, S_names, nm);
    for (int64_t i = 0; i < n; i++) {
        OBJS(l)[i] = OBJS(x->attr)[2 * i + 1];
        OBJS(nm)[i] = mk_char(OBJS(x->attr)[2 * i]->sym.name);
    }
    unprotect(1);
    return l;
}
BI(bi_set_attributes) {
    Obj *x = maybe_dup(argv[0]);
    protect(x);
    Obj *v = argv[argc - 1];
    x->attr = NULL;
    if (v != R_Nil) {
        Obj *nm = getattr(v, S_names);
        for (int64_t i = 0; i < LEN(v); i++) setattr(x, mk_sym(CS(OBJS(nm)[i])), OBJS(v)[i]);
    }
    unprotect(1);
    return x;
}
BI(bi_structure) {
    if (argc < 1) rerror(call, "argument \".Data\" is missing, with no default");
    Obj *x = argv[0];
    x = x->named || (x->flags & F_PERM) ? shallow_dup(x) : x;
    protect(x);
    for (int i = 1; i < argc; i++) {
        if (!names || !names[i]) continue;
        const char *n = names[i]->sym.name;
        if (!strcmp(n, ".Names") || !strcmp(n, "names")) {
            Obj *av[2] = {x, argv[i]};
            x = bi_set_names(call, 2, av, NULL, env);
            unprotect(1);
            protect(x);
        } else if (!strcmp(n, "dim")) setattr(x, S_dim, argv[i] == R_Nil ? R_Nil : coerce_vec(argv[i], T_INT));
        else setattr(x, mk_sym(n), argv[i]);
    }
    unprotect(1);
    return x;
}

BI(bi_levels) { return getattr(argv[0], S_levels); }
BI(bi_set_levels) {
    Obj *x = maybe_dup(argv[0]);
    protect(x);
    setattr(x, S_levels, argv[argc - 1]);
    unprotect(1);
    return x;
}

BI(bi_dim) {
    Obj *x = argv[0];
    if (inherits(x, "data.frame")) {
        Obj *rn = getattr(x, S_rowNames);
        Obj *r = alloc_vec(T_INT, 2);
        int nr = 0;
        if (rn != R_Nil) {
            if (rn->type == T_INT && LEN(rn) == 2 && INTS(rn)[0] == NA_INT) nr = abs(INTS(rn)[1]);
            else nr = (int)LEN(rn);
        }
        INTS(r)[0] = nr;
        INTS(r)[1] = (int)LEN(x);
        return r;
    }
    return getattr(x, S_dim);
}
BI(bi_set_dim) {
    Obj *x = maybe_dup(argv[0]);
    protect(x);
    Obj *v = argv[argc - 1];
    if (v == R_Nil) {
        setattr(x, S_dim, R_Nil);
        setattr(x, S_dimnames, R_Nil);
        unprotect(1);
        return x;
    }
    v = coerce_vec(v, T_INT);
    protect(v);
    int64_t p = 1;
    for (int64_t i = 0; i < LEN(v); i++) p *= INTS(v)[i];
    if (p != r_length(x)) rerror(call, "dims [product %lld] do not match the length of object [%lld]", (long long)p, (long long)r_length(x));
    setattr(x, S_names, R_Nil);
    setattr(x, S_dimnames, R_Nil);
    setattr(x, S_dim, v);
    unprotect(2);
    return x;
}
BI(bi_dimnames) {
    Obj *x = argv[0];
    if (inherits(x, "data.frame")) {
        Obj *l = mk_list(2);
        protect(l);
        Obj *rn = getattr(x, S_rowNames);
        if (rn->type == T_INT && LEN(rn) == 2 && INTS(rn)[0] == NA_INT) {
            int n = abs(INTS(rn)[1]);
            Obj *s = alloc_vec(T_STR, n);
            OBJS(l)[0] = s;
            for (int i = 0; i < n; i++) { char b[16]; snprintf(b, sizeof b, "%d", i + 1); OBJS(s)[i] = mk_char(b); }
        } else OBJS(l)[0] = as_char_vec(rn);
        OBJS(l)[1] = getattr(x, S_names);
        unprotect(1);
        return l;
    }
    return getattr(x, S_dimnames);
}
BI(bi_set_dimnames) {
    Obj *x = maybe_dup(argv[0]);
    protect(x);
    Obj *v = argv[argc - 1];
    if (v != R_Nil) {
        v = shallow_dup(v);
        protect(v);
        for (int64_t i = 0; i < LEN(v); i++)
            if (OBJS(v)[i] != R_Nil && OBJS(v)[i]->type != T_STR) OBJS(v)[i] = as_char_vec(OBJS(v)[i]);
        unprotect(1);
    }
    setattr(x, S_dimnames, v);
    unprotect(1);
    return x;
}

BI(bi_unlist) {
    const char *f[] = {"x", "recursive", "use.names"};
    Obj *a[3];
    MATCH(f, a);
    return unlist_obj(a[0], lgl_arg(a[2], 1));
}

BI(bi_rev) {
    Obj *x = argv[0];
    int64_t n = r_length(x);
    if (x == R_Nil) return R_Nil;
    Obj *idx = alloc_vec(T_DBL, n);
    protect(idx);
    for (int64_t i = 0; i < n; i++) DBLS(idx)[i] = (double)(n - i);
    Obj *r = subset(x, 1, &idx, 1, call);
    unprotect(1);
    return r;
}

BI(bi_seq_len) {
    double d = as_dbl1(argv[0]);
    if (isnan(d) || d < 0) rerror(call, "argument of length 0");
    int64_t n = (int64_t)d;
    Obj *r = alloc_vec(T_INT, n);
    for (int64_t i = 0; i < n; i++) INTS(r)[i] = (int)i + 1;
    return r;
}
BI(bi_seq_along) {
    int64_t n = r_length(argv[0]);
    Obj *r = alloc_vec(T_INT, n);
    for (int64_t i = 0; i < n; i++) INTS(r)[i] = (int)i + 1;
    return r;
}

Obj *seq_colon(Obj *a, Obj *b, Obj *call) {
    if (LEN(a) == 0 || LEN(b) == 0) rerror(call, "argument of length 0");
    double from = as_dbl1(a), to = as_dbl1(b);
    if (isnan(from) || isnan(to)) rerror(call, "NA/NaN argument");
    int64_t n = (int64_t)(fabs(to - from) + 1e-10) + 1;
    int useint = from == floor(from) && fabs(from) <= INT32_MAX && fabs(to) <= INT32_MAX &&
                 (a->type == T_INT || a->type == T_LGL || from == (int)from);
    if (useint && from == (int)from) {
        Obj *r = alloc_vec(T_INT, n);
        int f = (int)from;
        for (int64_t i = 0; i < n; i++) INTS(r)[i] = from <= to ? f + (int)i : f - (int)i;
        return r;
    }
    Obj *r = alloc_vec(T_DBL, n);
    for (int64_t i = 0; i < n; i++) DBLS(r)[i] = from <= to ? from + (double)i : from - (double)i;
    return r;
}
BI(bi_colon) {
    if (argc != 2) rerror(call, "operator needs two arguments");
    if (inherits(argv[0], "factor")) rerror(call, "factor interaction is not supported");
    return seq_colon(argv[0], argv[1], call);
}

BI(bi_seq) {
    const char *f[] = {"from", "to", "by", "length.out", "along.with", "..."};
    Obj *a[6];
    MATCH(f, a);
    if (a[4]) {
        int64_t n = r_length(a[4]);
        Obj *r = alloc_vec(T_INT, n);
        for (int64_t i = 0; i < n; i++) INTS(r)[i] = (int)i + 1;
        return r;
    }
    if (a[0] && !a[1] && !a[2] && !a[3]) {
        Obj *x = a[0];
        if (LEN(x) == 1 && is_numeric(x)) {
            Obj *one = mk_int(1);
            protect(one);
            Obj *r = seq_colon(one, x, call);
            unprotect(1);
            return r;
        }
        int64_t n = r_length(x);
        Obj *r = alloc_vec(T_INT, n);
        for (int64_t i = 0; i < n; i++) INTS(r)[i] = (int)i + 1;
        return r;
    }
    int has_from = a[0] != NULL, has_to = a[1] != NULL;
    double from = has_from ? as_dbl1(a[0]) : 1, to = has_to ? as_dbl1(a[1]) : 1;
    int intlike = (!a[0] || a[0]->type == T_INT || a[0]->type == T_LGL) && (!a[2] || a[2]->type == T_INT || a[2]->type == T_LGL);
    if (a[3]) {
        int64_t n = (int64_t)ceil(as_dbl1(a[3]));
        double by;
        if (has_from && has_to) by = n > 1 ? (to - from) / (double)(n - 1) : 0;
        else if (a[2]) by = as_dbl1(a[2]);
        else by = 1;
        if (!has_from && has_to) from = to - by * (double)(n - 1);
        int allint = from == floor(from) && by == floor(by) && (intlike || (has_from && has_to && a[0]->type != T_DBL));
        if (!has_from && !has_to && !a[2]) allint = 1;
        if (allint && !(has_from && a[0]->type == T_DBL && has_to)) {
            Obj *r = alloc_vec(T_INT, n);
            for (int64_t i = 0; i < n; i++) INTS(r)[i] = (int)(from + by * (double)i);
            return r;
        }
        Obj *r = alloc_vec(T_DBL, n);
        for (int64_t i = 0; i < n; i++) DBLS(r)[i] = from + by * (double)i;
        if (has_from && has_to && n > 0) DBLS(r)[n - 1] = to;
        return r;
    }
    if (!a[2]) {
        Obj *fa = has_from ? a[0] : mk_int(1);
        protect(fa);
        Obj *r = seq_colon(fa, has_to ? a[1] : mk_int(1), call);
        unprotect(1);
        return r;
    }
    double by = as_dbl1(a[2]);
    if (by == 0 && from == to) return a[0];
    if (by == 0) rerror(call, "invalid '(to - from)/by' in seq(.)");
    double nn = (to - from) / by;
    if (nn < 0) rerror(call, "wrong sign in 'by' argument");
    int64_t n = (int64_t)(nn + 1e-10) + 1;
    if (intlike && from == floor(from) && by == floor(by)) {
        Obj *r = alloc_vec(T_INT, n);
        for (int64_t i = 0; i < n; i++) INTS(r)[i] = (int)(from + by * (double)i);
        return r;
    }
    Obj *r = alloc_vec(T_DBL, n);
    for (int64_t i = 0; i < n; i++) DBLS(r)[i] = from + by * (double)i;
    return r;
}

BI(bi_rep) {
    const char *f[] = {"x", "times", "length.out", "each"};
    Obj *a[4];
    MATCH(f, a);
    Obj *x = a[0] ? a[0] : R_Nil;
    int64_t n = r_length(x);
    int64_t each = a[3] ? as_int1(a[3]) : 1;
    if (each < 0 || each == NA_INT) each = 1;
    // expand by each
    int64_t m = n * each;
    int64_t *src = xmalloc(sizeof(int64_t) * (size_t)(m ? m : 1));
    for (int64_t i = 0; i < m; i++) src[i] = i / each;
    int64_t total;
    int64_t *idx;
    if (a[2] && as_dbl1(a[2]) == as_dbl1(a[2]) && !(a[2]->type == T_LGL && LGLS(a[2])[0] == NA_LGL)) {
        total = (int64_t)as_dbl1(a[2]);
        idx = xmalloc(sizeof(int64_t) * (size_t)(total ? total : 1));
        for (int64_t i = 0; i < total; i++) idx[i] = m ? src[i % m] : -1;
    } else if (a[1] && LEN(a[1]) > 1) {
        Obj *t = coerce_vec(a[1], T_INT);
        if (LEN(t) != m) rerror(call, "invalid 'times' argument");
        total = 0;
        for (int64_t i = 0; i < m; i++) total += INTS(t)[i];
        idx = xmalloc(sizeof(int64_t) * (size_t)(total ? total : 1));
        int64_t k = 0;
        for (int64_t i = 0; i < m; i++) for (int j = 0; j < INTS(t)[i]; j++) idx[k++] = src[i];
    } else {
        int64_t times = a[1] ? (int64_t)as_dbl1(a[1]) : 1;
        if (times < 0) rerror(call, "invalid 'times' argument");
        total = m * times;
        idx = xmalloc(sizeof(int64_t) * (size_t)(total ? total : 1));
        for (int64_t i = 0; i < total; i++) idx[i] = src[i % m];
    }
    free(src);
    Type t = x->type == T_NULL ? T_LGL : x->type;
    if (x == R_Nil) { free(idx); return R_Nil; }
    Obj *r = alloc_vec(t, total);
    protect(r);
    for (int64_t i = 0; i < total; i++) {
        int64_t k = idx[i];
        switch (t) {
        case T_LGL: case T_INT: INTS(r)[i] = INTS(x)[k]; break;
        case T_DBL: DBLS(r)[i] = DBLS(x)[k]; break;
        case T_STR: case T_LIST: OBJS(r)[i] = OBJS(x)[k]; break;
        default: break;
        }
    }
    Obj *nm = getattr(x, S_names);
    if (nm != R_Nil) {
        Obj *rn = alloc_vec(T_STR, total);
        for (int64_t i = 0; i < total; i++) OBJS(rn)[i] = OBJS(nm)[idx[i]];
        setattr(r, S_names, rn);
    }
    if (inherits(x, "factor")) { setattr(r, S_levels, getattr(x, S_levels)); setattr(r, S_class, getattr(x, S_class)); }
    free(idx);
    unprotect(1);
    return r;
}
BI(bi_rep_len) {
    Obj *av[3] = {argv[0], argv[1]};
    Obj *nv[3] = {NULL, mk_sym("length.out")};
    return bi_rep(call, 2, av, nv, env);
}

BI(bi_which) {
    Obj *x = argv[0];
    if (x->type != T_LGL) rerror(call, "argument to 'which' is not logical");
    int64_t n = LEN(x), cnt = 0;
    for (int64_t i = 0; i < n; i++) if (LGLS(x)[i] == 1) cnt++;
    Obj *r = alloc_vec(T_INT, cnt);
    protect(r);
    Obj *nm = getattr(x, S_names);
    Obj *rn = nm != R_Nil ? alloc_vec(T_STR, cnt) : R_Nil;
    int64_t k = 0;
    for (int64_t i = 0; i < n; i++)
        if (LGLS(x)[i] == 1) {
            if (rn != R_Nil) OBJS(rn)[k] = OBJS(nm)[i];
            INTS(r)[k++] = (int)i + 1;
        }
    if (rn != R_Nil) setattr(r, S_names, rn);
    unprotect(1);
    return r;
}
static Obj *which_ext(Obj *x, int max, Obj *call) {
    Obj *d = coerce_vec(x, T_DBL);
    int64_t best = -1;
    for (int64_t i = 0; i < LEN(d); i++) {
        double v = DBLS(d)[i];
        if (isnan(v)) continue;
        if (best < 0 || (max ? v > DBLS(d)[best] : v < DBLS(d)[best])) best = i;
    }
    if (best < 0) return alloc_vec(T_INT, 0);
    Obj *r = mk_int((int)best + 1);
    Obj *nm = getattr(x, S_names);
    if (nm != R_Nil) { protect(r); setattr(r, S_names, mk_strobj(OBJS(nm)[best])); unprotect(1); }
    return r;
}
BI(bi_which_max) { return which_ext(argv[0], 1, call); }
BI(bi_which_min) { return which_ext(argv[0], 0, call); }

// match(x, table, nomatch)
static Obj *match_impl(Obj *x, Obj *table, int nomatch) {
    Obj *xs = as_char_vec(inherits(x, "factor") ? coerce_vec(x, T_STR) : x);
    protect(xs);
    Obj *ts = as_char_vec(inherits(table, "factor") ? coerce_vec(table, T_STR) : table);
    protect(ts);
    int64_t n = LEN(xs), m = LEN(ts);
    Obj *r = alloc_vec(T_INT, n);
    // hash table of the table's strings
    int64_t cap = 16;
    while (cap < m * 2) cap *= 2;
    int64_t *slots = xmalloc(sizeof(int64_t) * (size_t)cap);
    for (int64_t i = 0; i < cap; i++) slots[i] = -1;
    int numeric = (x->type == T_DBL || x->type == T_INT || x->type == T_LGL) && (table->type == T_DBL || table->type == T_INT || table->type == T_LGL);
    for (int64_t i = 0; i < m; i++) {
        const char *s = CS(OBJS(ts)[i]);
        uint32_t h = 2166136261u;
        for (const char *p = s; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
        if (OBJS(ts)[i] == R_NaString) h ^= 0x5bd1e995;
        int64_t j = h & (uint32_t)(cap - 1);
        int dup = 0;
        while (slots[j] >= 0) {
            Obj *o = OBJS(ts)[slots[j]];
            if ((o == R_NaString) == (OBJS(ts)[i] == R_NaString) && !strcmp(CS(o), s)) { dup = 1; break; }
            j = (j + 1) & (cap - 1);
        }
        if (!dup) slots[j] = i;
    }
    for (int64_t i = 0; i < n; i++) {
        Obj *c = OBJS(xs)[i];
        const char *s = CS(c);
        uint32_t h = 2166136261u;
        for (const char *p = s; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
        if (c == R_NaString) h ^= 0x5bd1e995;
        int64_t j = h & (uint32_t)(cap - 1);
        int found = nomatch;
        while (slots[j] >= 0) {
            Obj *o = OBJS(ts)[slots[j]];
            if ((o == R_NaString) == (c == R_NaString) && !strcmp(CS(o), s)) { found = (int)slots[j] + 1; break; }
            j = (j + 1) & (cap - 1);
        }
        INTS(r)[i] = found;
    }
    (void)numeric;
    free(slots);
    unprotect(2);
    return r;
}
BI(bi_match) {
    const char *f[] = {"x", "table", "nomatch", "incomparables"};
    Obj *a[4];
    MATCH(f, a);
    int nomatch = a[2] ? as_int1(a[2]) : NA_INT;
    return match_impl(a[0], a[1], nomatch);
}
BI(bi_in) {
    Obj *m = match_impl(argv[0], argv[1], 0);
    Obj *r = alloc_vec(T_LGL, LEN(m));
    for (int64_t i = 0; i < LEN(m); i++) LGLS(r)[i] = INTS(m)[i] > 0;
    return r;
}

static Obj *dup_flags(Obj *x, int fromlast) {
    Obj *xs = x->type == T_LIST ? x : as_char_vec(x);
    protect(xs);
    int64_t n = LEN(xs);
    Obj *r = alloc_vec(T_LGL, n);
    protect(r);
    if (x->type == T_LIST) {
        for (int64_t i = 0; i < n; i++) {
            int64_t ii = fromlast ? n - 1 - i : i;
            LGLS(r)[ii] = 0;
            for (int64_t k = 0; k < i; k++) {
                int64_t kk = fromlast ? n - 1 - k : k;
                if (r_identical(OBJS(xs)[ii], OBJS(xs)[kk])) { LGLS(r)[ii] = 1; break; }
            }
        }
        unprotect(2);
        return r;
    }
    int64_t cap = 16;
    while (cap < n * 2) cap *= 2;
    int64_t *slots = xmalloc(sizeof(int64_t) * (size_t)cap);
    for (int64_t i = 0; i < cap; i++) slots[i] = -1;
    for (int64_t k = 0; k < n; k++) {
        int64_t i = fromlast ? n - 1 - k : k;
        Obj *c = OBJS(xs)[i];
        uint32_t h = 2166136261u;
        for (const char *p = CS(c); *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
        if (c == R_NaString) h ^= 0x5bd1e995;
        int64_t j = h & (uint32_t)(cap - 1);
        int dup = 0;
        while (slots[j] >= 0) {
            Obj *o = OBJS(xs)[slots[j]];
            if ((o == R_NaString) == (c == R_NaString) && !strcmp(CS(o), CS(c))) { dup = 1; break; }
            j = (j + 1) & (cap - 1);
        }
        if (!dup) slots[j] = i;
        LGLS(r)[i] = dup;
    }
    free(slots);
    unprotect(2);
    return r;
}
BI(bi_duplicated) {
    const char *f[] = {"x", "incomparables", "fromLast", "..."};
    Obj *a[4];
    MATCH(f, a);
    return dup_flags(a[0], lgl_arg(a[2], 0));
}
BI(bi_unique) {
    Obj *x = argv[0];
    if (x == R_Nil) return R_Nil;
    Obj *d = dup_flags(x, 0);
    protect(d);
    for (int64_t i = 0; i < LEN(d); i++) LGLS(d)[i] = !LGLS(d)[i];
    Obj *y = x;
    if (getattr(x, S_names) != R_Nil && x->type != T_LIST) { y = shallow_dup(x); setattr(y, S_names, R_Nil); }
    protect(y);
    Obj *r = subset(y, 1, &d, 1, call);
    unprotect(2);
    return r;
}
BI(bi_anyDuplicated) {
    Obj *d = dup_flags(argv[0], 0);
    for (int64_t i = 0; i < LEN(d); i++) if (LGLS(d)[i]) return mk_int((int)i + 1);
    return mk_int(0);
}
BI(bi_tabulate) {
    Obj *x = coerce_vec(argv[0], T_INT);
    protect(x);
    int nb = 0;
    for (int64_t i = 0; i < LEN(x); i++) if (INTS(x)[i] != NA_INT && INTS(x)[i] > nb) nb = INTS(x)[i];
    if (argc > 1) nb = as_int1(argv[1]);
    Obj *r = alloc_vec(T_INT, nb);
    for (int64_t i = 0; i < LEN(x); i++) {
        int v = INTS(x)[i];
        if (v != NA_INT && v >= 1 && v <= nb) INTS(r)[v - 1]++;
    }
    unprotect(1);
    return r;
}

BI(bi_identical) {
    if (argc < 2) rerror(call, "identical needs two arguments");
    return mk_lgl(r_identical(argv[0], argv[1]));
}

// switch(EXPR, ...)
BI(bi_switch) {
    if (argc < 1) rerror(call, "'EXPR' is missing");
    Obj *x = force(argv[0]);
    if (!is_atomic(x) || LEN(x) != 1) rerror(call, "EXPR must be a length 1 vector");
    if (x->type == T_STR) {
        const char *s = CS(OBJS(x)[0]);
        int dflt = -1, ndflt = 0;
        for (int i = 1; i < argc; i++) {
            const char *nm = names && names[i] ? names[i]->sym.name : NULL;
            if (!nm) { dflt = i; ndflt++; continue; }
            if (!strcmp(nm, s)) {
                // fall through empty alternatives
                int k = i;
                while (k < argc && argv[k] == R_Missing) k++;
                if (k >= argc) return R_Nil;
                return force(argv[k]);
            }
        }
        if (ndflt > 1) rerror(call, "duplicate 'switch' defaults");
        if (dflt > 0) return force(argv[dflt]);
        R_Visible = 0;
        return R_Nil;
    }
    int k = as_int1(x);
    if (k != NA_INT && k >= 1 && k < argc) {
        if (argv[k] == R_Missing) rerror(call, "empty alternative in numeric switch");
        return force(argv[k]);
    }
    R_Visible = 0;
    return R_Nil;
}

// --- indexing builtins ---
static int drop_arg(int *argc, Obj **argv, Obj **names, int *exact) {
    int drop = 1;
    int k = 0;
    for (int i = 0; i < *argc; i++) {
        if (names && names[i] && !strcmp(names[i]->sym.name, "drop")) { drop = as_lgl1(argv[i]) != 0; continue; }
        if (names && names[i] && !strcmp(names[i]->sym.name, "exact")) { if (exact) *exact = as_lgl1(argv[i]) != 0; continue; }
        argv[k] = argv[i];
        if (names) names[k] = names[i];
        k++;
    }
    *argc = k;
    return drop;
}

BI(bi_subset) {
    if (argc < 1) return R_Nil;
    Obj *x = argv[0];
    Obj *av[argc], *nv[argc];
    for (int i = 0; i < argc; i++) { av[i] = argv[i]; nv[i] = names ? names[i] : NULL; }
    int n = argc;
    int drop = drop_arg(&n, av, nv, NULL);
    return subset(x, n - 1, av + 1, drop, call);
}
BI(bi_subset2) {
    if (argc < 1) return R_Nil;
    Obj *av[argc], *nv[argc];
    for (int i = 0; i < argc; i++) { av[i] = argv[i]; nv[i] = names ? names[i] : NULL; }
    int n = argc, exact = 1;
    drop_arg(&n, av, nv, &exact);
    return subset2(av[0], n - 1, av + 1, exact, call);
}
BI(bi_dollar) {
    if (argc != 2) rerror(call, "invalid subsetting");
    Obj *x = argv[0];
    if (x->attr && get_class(x) != R_Nil) {
        Obj *r = dispatch_or_null("$", x, call, argc, argv, names, env);
        if (r) return r;
    }
    return dollar_get(x, as_cstr1(argv[1]), call);
}
BI(bi_subassign) {
    if (argc < 2) rerror(call, "invalid subassignment");
    Obj *val = argv[argc - 1];
    int n = argc - 1;
    if (names && names[argc - 1] && strcmp(names[argc - 1]->sym.name, "value")) val = argv[argc - 1];
    return subassign(argv[0], n - 1, argv + 1, val, call);
}
BI(bi_subassign2) {
    if (argc < 2) rerror(call, "invalid subassignment");
    return subassign2(argv[0], argc - 2, argv + 1, argv[argc - 1], call);
}
BI(bi_dollar_assign) {
    if (argc != 3) rerror(call, "invalid $<- call");
    Obj *x = argv[0];
    if (x->attr && get_class(x) != R_Nil) {
        Obj *r = dispatch_or_null("$<-", x, call, argc, argv, names, env);
        if (r) return r;
    }
    return dollar_set(x, as_cstr1(argv[1]), argv[2], call);
}

// --- apply family ---
BI(bi_lapply) {
    if (argc < 2) rerror(call, "argument \"FUN\" is missing, with no default");
    Obj *x = argv[0];
    Obj *fn = argv[1];
    if (fn->type == T_STR) fn = find_fun(mk_sym(CS(OBJS(fn)[0])), env);
    if (!is_function(fn)) rerror(call, "'%s' is not a function, character or symbol", "FUN");
    if (x->type == T_ENV) x = coerce_vec(x, T_LIST);
    int isfac = inherits(x, "factor");
    if (isfac) x = coerce_vec(x, T_STR);
    protect(x);
    int64_t n = r_length(x);
    Obj *r = mk_list(n);
    protect(r);
    int extra = argc - 2;
    Obj **av = xmalloc(sizeof(Obj *) * (size_t)(extra + 1));
    Obj **an = xmalloc(sizeof(Obj *) * (size_t)(extra + 1));
    for (int i = 0; i < extra; i++) { av[i + 1] = argv[i + 2]; an[i + 1] = names ? names[i + 2] : NULL; }
    an[0] = NULL;
    Obj *fcall = lang2(mk_sym("FUN"), lang3(S_bracket2, mk_sym("X"), mk_sym("i")));
    protect(fcall);
    for (int64_t i = 0; i < n; i++) {
        Obj *e = x->type == T_LIST || x->type == T_DOTS ? OBJS(x)[i] : vec_elt(x, i);
        av[0] = e;
        OBJS(r)[i] = apply_fn(fn, fcall, extra + 1, av, an, env);
    }
    free(av);
    free(an);
    Obj *nm = getattr(x, S_names);
    if (nm != R_Nil) setattr(r, S_names, nm);
    unprotect(3);
    return r;
}

// simplify a list of results like sapply does
Obj *sapply_simplify(Obj *l) {
    int64_t n = LEN(l);
    if (n == 0) return l;
    int64_t common = -1;
    Type t = T_NULL;
    for (int64_t i = 0; i < n; i++) {
        Obj *e = OBJS(l)[i];
        if (!is_atomic(e) && e->type != T_LIST) return l;
        if (inherits(e, "factor") || (e->attr && get_class(e) != R_Nil && e->type == T_LIST)) return l;
        int64_t len = LEN(e);
        if (common < 0) common = len;
        else if (common != len) return l;
        t = higher_type(t, e->type);
    }
    if (common == 1) {
        Obj *r = alloc_vec(t, n);
        protect(r);
        Obj *names = alloc_vec(T_STR, n);
        protect(names);
        int anyn = 0;
        for (int64_t i = 0; i < n; i++) {
            Obj *e = OBJS(l)[i];
            Obj *c = e->type == t ? e : coerce_vec(e, t);
            switch (t) {
            case T_LGL: case T_INT: INTS(r)[i] = INTS(c)[0]; break;
            case T_DBL: DBLS(r)[i] = DBLS(c)[0]; break;
            case T_STR: case T_LIST: OBJS(r)[i] = OBJS(c)[0]; break;
            default: break;
            }
            Obj *en = getattr(e, S_names);
            if (en != R_Nil) { OBJS(names)[i] = OBJS(en)[0]; anyn = 1; }
        }
        Obj *ln = getattr(l, S_names);
        if (ln != R_Nil) setattr(r, S_names, ln);
        else if (anyn) setattr(r, S_names, names);
        unprotect(2);
        return r;
    }
    if (common > 1) {
        Obj *r = alloc_vec(t, n * common);
        protect(r);
        for (int64_t i = 0; i < n; i++) {
            Obj *e = OBJS(l)[i];
            Obj *c = e->type == t ? e : coerce_vec(e, t);
            for (int64_t k = 0; k < common; k++) {
                int64_t at = i * common + k;
                switch (t) {
                case T_LGL: case T_INT: INTS(r)[at] = INTS(c)[k]; break;
                case T_DBL: DBLS(r)[at] = DBLS(c)[k]; break;
                case T_STR: case T_LIST: OBJS(r)[at] = OBJS(c)[k]; break;
                default: break;
                }
            }
        }
        Obj *dim = alloc_vec(T_INT, 2);
        INTS(dim)[0] = (int)common;
        INTS(dim)[1] = (int)n;
        setattr(r, S_dim, dim);
        Obj *rn = getattr(OBJS(l)[0], S_names), *cn = getattr(l, S_names);
        if (rn != R_Nil || cn != R_Nil) {
            Obj *dn = mk_list(2);
            OBJS(dn)[0] = rn;
            OBJS(dn)[1] = cn;
            setattr(r, S_dimnames, dn);
        }
        unprotect(1);
        return r;
    }
    return l;
}
BI(bi_simplify2array) { return sapply_simplify(argv[0]); }

BI(bi_vapply) {
    // vapply(X, FUN, FUN.VALUE, ..., USE.NAMES = TRUE)
    if (argc < 3) rerror(call, "argument \"FUN.VALUE\" is missing, with no default");
    Obj *x = argv[0];
    Obj *fv = argv[2];
    int use_names = 1;
    Obj *av[argc], *nv[argc];
    int k = 0;
    av[k] = x; nv[k++] = NULL;
    av[k] = argv[1]; nv[k++] = NULL;
    for (int i = 3; i < argc; i++) {
        if (names && names[i] && !strcmp(names[i]->sym.name, "USE.NAMES")) { use_names = as_lgl1(argv[i]) == 1; continue; }
        av[k] = argv[i]; nv[k++] = names ? names[i] : NULL;
    }
    Obj *l = bi_lapply(call, k, av, nv, env);
    protect(l);
    for (int64_t i = 0; i < LEN(l); i++) {
        Obj *e = OBJS(l)[i];
        if (LEN(e) != LEN(fv)) rerror(call, "values must be length %lld,\n but FUN(X[[%lld]]) result is length %lld", (long long)LEN(fv), (long long)i + 1, (long long)LEN(e));
        int ok = e->type == fv->type || (fv->type == T_DBL && (e->type == T_INT || e->type == T_LGL)) || (fv->type == T_INT && e->type == T_LGL);
        if (!ok) rerror(call, "values must be type '%s',\n but FUN(X[[%lld]]) result is type '%s'", type_name(fv), (long long)i + 1, type_name(e));
        if (e->type != fv->type) { Obj *c = coerce_vec(e, fv->type); copy_attrs(c, e); OBJS(l)[i] = c; }
    }
    if (use_names && x->type == T_STR && getattr(l, S_names) == R_Nil) setattr(l, S_names, x);
    if (!use_names) setattr(l, S_names, R_Nil);
    Obj *r;
    if (LEN(l) == 0) r = alloc_vec(fv->type, 0);
    else r = sapply_simplify(l);
    unprotect(1);
    return r;
}

BI(bi_Reduce_dummy) { return R_Nil; }

// --- matrices ---
BI(bi_matrix) {
    const char *f[] = {"data", "nrow", "ncol", "byrow", "dimnames"};
    Obj *a[5];
    MATCH(f, a);
    Obj *data = a[0] ? a[0] : mk_lgl(NA_LGL);
    if (data->type == T_LIST && 0) {}
    int64_t len = r_length(data);
    int nr = a[1] ? as_int1(a[1]) : -1, nc = a[2] ? as_int1(a[2]) : -1;
    if (nr < 0 && nc < 0) { nr = (int)len; nc = 1; }
    else if (nr < 0) nr = (int)((len + nc - 1) / (nc ? nc : 1));
    else if (nc < 0) nc = (int)((len + nr - 1) / (nr ? nr : 1));
    int64_t n = (int64_t)nr * nc;
    if (len > 0 && n > 0 && ((n % len) && (len % (nr ? nr : 1)) && (len % (nc ? nc : 1))))
        rwarning(call, "data length [%lld] is not a sub-multiple or multiple of the number of rows [%d]", (long long)len, nr);
    else if (len > n && n > 0) rwarning(call, "data length differs from size of matrix: [%lld != %d x %d]", (long long)len, nr, nc);
    int byrow = lgl_arg(a[3], 0);
    Type t = data->type == T_NULL ? T_LGL : data->type;
    if (inherits(data, "factor")) { data = coerce_vec(data, T_STR); t = T_STR; }
    protect(data);
    Obj *r = alloc_vec(t, n);
    protect(r);
    for (int64_t k = 0; k < n; k++) {
        int64_t i = k % nr, j = k / nr;
        int64_t src = byrow ? (i * nc + j) : k;
        if (len == 0) { if (t == T_LGL) LGLS(r)[k] = NA_LGL; continue; }
        src %= len;
        switch (t) {
        case T_LGL: case T_INT: INTS(r)[k] = INTS(data)[src]; break;
        case T_DBL: DBLS(r)[k] = DBLS(data)[src]; break;
        case T_STR: case T_LIST: OBJS(r)[k] = OBJS(data)[src]; break;
        default: break;
        }
    }
    Obj *dim = alloc_vec(T_INT, 2);
    INTS(dim)[0] = nr;
    INTS(dim)[1] = nc;
    setattr(r, S_dim, dim);
    if (a[4] && a[4] != R_Nil) setattr(r, S_dimnames, a[4]);
    unprotect(2);
    return r;
}

BI(bi_array) {
    const char *f[] = {"data", "dim", "dimnames"};
    Obj *a[3];
    MATCH(f, a);
    Obj *data = a[0] ? a[0] : mk_lgl(NA_LGL);
    protect(data);
    Obj *dim = a[1] ? coerce_vec(a[1], T_INT) : mk_int((int)r_length(data));
    protect(dim);
    int64_t n = 1;
    for (int64_t i = 0; i < LEN(dim); i++) n *= INTS(dim)[i];
    int64_t len = r_length(data);
    Obj *r = alloc_vec(data->type == T_NULL ? T_LGL : data->type, n);
    protect(r);
    for (int64_t k = 0; k < n; k++) {
        if (!len) { INTS(r)[k] = NA_INT; continue; }
        switch (r->type) {
        case T_LGL: case T_INT: INTS(r)[k] = INTS(data)[k % len]; break;
        case T_DBL: DBLS(r)[k] = DBLS(data)[k % len]; break;
        default: OBJS(r)[k] = OBJS(data)[k % len]; break;
        }
    }
    setattr(r, S_dim, dim);
    if (a[2] && a[2] != R_Nil) setattr(r, S_dimnames, a[2]);
    unprotect(3);
    return r;
}

int nrows(Obj *x) {
    Obj *dim = getattr(x, S_dim);
    if (dim != R_Nil) return INTS(dim)[0];
    if (inherits(x, "data.frame")) { Obj *d = bi_dim(R_Nil, 1, &x, NULL, R_Nil); return INTS(d)[0]; }
    return (int)r_length(x);
}
int ncols(Obj *x) {
    Obj *dim = getattr(x, S_dim);
    if (dim != R_Nil && LEN(dim) >= 2) return INTS(dim)[1];
    if (inherits(x, "data.frame")) return (int)LEN(x);
    return 1;
}

BI(bi_t) {
    Obj *x = argv[0];
    Obj *dim = getattr(x, S_dim);
    int nr, nc;
    Obj *rn = R_Nil, *cn = R_Nil;
    if (dim == R_Nil) { nr = 1; nc = (int)LEN(x); cn = getattr(x, S_names); }
    else {
        nr = INTS(dim)[1];
        nc = INTS(dim)[0];
        Obj *dn = getattr(x, S_dimnames);
        if (dn != R_Nil) { rn = OBJS(dn)[1]; cn = OBJS(dn)[0]; }
    }
    if (dim == R_Nil) { nr = 1; }
    Obj *r = alloc_vec(x->type, (int64_t)nr * nc);
    protect(r);
    // result[i, j] = x[j, i]; x has nc rows (or is a vector)
    int xr = dim == R_Nil ? (int)LEN(x) : INTS(dim)[0];
    for (int i = 0; i < nr; i++)
        for (int j = 0; j < nc; j++) {
            int64_t src = dim == R_Nil ? j : (int64_t)i * xr + j, dst = (int64_t)j * nr + i;
            switch (x->type) {
            case T_LGL: case T_INT: INTS(r)[dst] = INTS(x)[src]; break;
            case T_DBL: DBLS(r)[dst] = DBLS(x)[src]; break;
            default: OBJS(r)[dst] = OBJS(x)[src]; break;
            }
        }
    Obj *d = alloc_vec(T_INT, 2);
    INTS(d)[0] = nr;
    INTS(d)[1] = nc;
    setattr(r, S_dim, d);
    if (rn != R_Nil || cn != R_Nil) {
        Obj *dn = mk_list(2);
        OBJS(dn)[0] = rn;
        OBJS(dn)[1] = cn;
        setattr(r, S_dimnames, dn);
    }
    unprotect(1);
    return r;
}

BI(bi_matmul) {
    Obj *x = coerce_vec(argv[0], T_DBL);
    protect(x);
    Obj *y = coerce_vec(argv[1], T_DBL);
    protect(y);
    Obj *dx = getattr(argv[0], S_dim), *dy = getattr(argv[1], S_dim);
    int xr, xc, yr, yc;
    if (dx != R_Nil) { xr = INTS(dx)[0]; xc = INTS(dx)[1]; }
    else { xr = 1; xc = (int)LEN(x); }
    if (dy != R_Nil) { yr = INTS(dy)[0]; yc = INTS(dy)[1]; }
    else {
        if (dx != R_Nil && xc == LEN(y)) { yr = (int)LEN(y); yc = 1; }
        else if (dx != R_Nil && xc == 1) { yr = 1; yc = (int)LEN(y); }
        else { yr = (int)LEN(y); yc = 1; }
    }
    if (dx == R_Nil && dy != R_Nil) {
        if (LEN(x) == yr) { xr = 1; xc = yr; }
        else if (yr == 1) { xr = (int)LEN(x); xc = 1; }
    }
    if (dx == R_Nil && dy == R_Nil) { xr = 1; xc = (int)LEN(x); yr = (int)LEN(y); yc = 1; if (xc != yr) { xr = (int)LEN(x); xc = 1; yr = 1; yc = (int)LEN(y); } }
    if (xc != yr) rerror(call, "non-conformable arguments");
    Obj *r = alloc_vec(T_DBL, (int64_t)xr * yc);
    protect(r);
    for (int i = 0; i < xr; i++)
        for (int j = 0; j < yc; j++) {
            long double s = 0;
            for (int k = 0; k < xc; k++) s += (long double)DBLS(x)[(int64_t)k * xr + i] * DBLS(y)[(int64_t)j * yr + k];
            DBLS(r)[(int64_t)j * xr + i] = (double)s;
        }
    Obj *d = alloc_vec(T_INT, 2);
    INTS(d)[0] = xr;
    INTS(d)[1] = yc;
    setattr(r, S_dim, d);
    Obj *rn = R_Nil, *cn = R_Nil;
    if (dx != R_Nil) { Obj *dn = getattr(argv[0], S_dimnames); if (dn != R_Nil) rn = OBJS(dn)[0]; }
    if (dy != R_Nil) { Obj *dn = getattr(argv[1], S_dimnames); if (dn != R_Nil) cn = OBJS(dn)[1]; }
    if (rn != R_Nil || cn != R_Nil) {
        Obj *dn = mk_list(2);
        OBJS(dn)[0] = rn;
        OBJS(dn)[1] = cn;
        setattr(r, S_dimnames, dn);
    }
    unprotect(3);
    return r;
}

static Obj *bind(Obj *call, int argc, Obj **argv, Obj **names, int byrow) {
    // cbind / rbind of vectors and matrices
    int n = 0;
    Obj *items[argc ? argc : 1];
    Obj *labels[argc ? argc : 1];
    for (int i = 0; i < argc; i++) {
        if (names && names[i] && (!strcmp(names[i]->sym.name, "deparse.level") || !strcmp(names[i]->sym.name, "stringsAsFactors"))) continue;
        if (argv[i] == R_Nil) continue;
        items[n] = argv[i];
        labels[n] = names ? names[i] : NULL;
        n++;
    }
    if (n == 0) return R_Nil;
    int len = 0;
    Type t = T_LGL;
    for (int i = 0; i < n; i++) {
        Obj *x = items[i];
        Obj *dim = getattr(x, S_dim);
        int l = dim != R_Nil ? INTS(dim)[byrow ? 1 : 0] : (int)LEN(x);
        if (l > len) len = l;
        t = higher_type(t, inherits(x, "factor") ? T_STR : x->type);
    }
    int total = 0;
    for (int i = 0; i < n; i++) {
        Obj *dim = getattr(items[i], S_dim);
        total += dim != R_Nil ? INTS(dim)[byrow ? 0 : 1] : 1;
    }
    Obj *r = alloc_vec(t, (int64_t)len * total);
    protect(r);
    Obj *labs = alloc_vec(T_STR, total);
    protect(labs);
    Obj *other = R_Nil;
    int anylab = 0;
    int at = 0;
    for (int i = 0; i < n; i++) {
        Obj *x = items[i];
        Obj *c = x->type == t ? x : coerce_vec(inherits(x, "factor") ? coerce_vec(x, T_STR) : x, t);
        protect(c);
        Obj *dim = getattr(x, S_dim);
        int m = dim != R_Nil ? INTS(dim)[byrow ? 0 : 1] : 1;
        int xl = dim != R_Nil ? INTS(dim)[byrow ? 1 : 0] : (int)LEN(x);
        if (dim != R_Nil) {
            Obj *dn = getattr(x, S_dimnames);
            if (dn != R_Nil) {
                Obj *mine = OBJS(dn)[byrow ? 0 : 1], *oth = OBJS(dn)[byrow ? 1 : 0];
                if (mine != R_Nil) { for (int k = 0; k < m; k++) OBJS(labs)[at + k] = OBJS(mine)[k]; anylab = 1; }
                if (oth != R_Nil && other == R_Nil) other = oth;
            }
        } else {
            if (labels[i]) { OBJS(labs)[at] = mk_char(labels[i]->sym.name); anylab = 1; }
            Obj *nm = getattr(x, S_names);
            if (nm != R_Nil && other == R_Nil && LEN(x) == len) other = nm;
        }
        for (int k = 0; k < m; k++)
            for (int e = 0; e < len; e++) {
                int64_t src = dim != R_Nil ? (byrow ? (int64_t)(e % xl) * INTS(dim)[0] + k : (int64_t)k * xl + (e % xl)) : (xl ? e % xl : 0);
                int row = byrow ? at + k : e, col = byrow ? e : at + k;
                int64_t dst = (int64_t)col * (byrow ? total : len) + row;
                switch (t) {
                case T_LGL: case T_INT: INTS(r)[dst] = xl ? INTS(c)[src] : NA_INT; break;
                case T_DBL: DBLS(r)[dst] = xl ? DBLS(c)[src] : R_NaReal; break;
                default: OBJS(r)[dst] = xl ? OBJS(c)[src] : R_NaString; break;
                }
            }
        at += m;
        unprotect(1);
    }
    Obj *d = alloc_vec(T_INT, 2);
    INTS(d)[0] = byrow ? total : len;
    INTS(d)[1] = byrow ? len : total;
    setattr(r, S_dim, d);
    if (anylab || other != R_Nil) {
        Obj *dn = mk_list(2);
        OBJS(dn)[byrow ? 0 : 1] = anylab ? labs : R_Nil;
        OBJS(dn)[byrow ? 1 : 0] = other;
        setattr(r, S_dimnames, dn);
    }
    unprotect(2);
    return r;
}
BI(bi_cbind) {
    for (int i = 0; i < argc; i++) if (inherits(argv[i], "data.frame")) {
        Obj *r = dispatch_or_null("cbind", argv[i], call, argc, argv, names, env);
        if (r) return r;
    }
    return bind(call, argc, argv, names, 0);
}
BI(bi_rbind) {
    for (int i = 0; i < argc; i++) if (inherits(argv[i], "data.frame")) {
        Obj *r = dispatch_or_null("rbind", argv[i], call, argc, argv, names, env);
        if (r) return r;
    }
    return bind(call, argc, argv, names, 1);
}

static Obj *margin_sums(Obj *call, int argc, Obj **argv, Obj **names, int rows, int mean) {
    const char *f[] = {"x", "na.rm", "dims"};
    Obj *a[3];
    MATCH(f, a);
    Obj *x = a[0];
    int narm = lgl_arg(a[1], 0);
    if (inherits(x, "data.frame")) {
        Obj *m = as_matrix(x);
        protect(m);
        Obj *av[2] = {m, mk_lgl(narm)};
        Obj *nv[2] = {NULL, mk_sym("na.rm")};
        Obj *r = margin_sums(call, 2, av, nv, rows, mean);
        unprotect(1);
        return r;
    }
    Obj *dim = getattr(x, S_dim);
    if (dim == R_Nil || LEN(dim) < 2) rerror(call, "'x' must be an array of at least two dimensions");
    int nr = INTS(dim)[0], nc = INTS(dim)[1];
    Obj *d = coerce_vec(x, T_DBL);
    protect(d);
    int n = rows ? nr : nc;
    Obj *r = alloc_vec(T_DBL, n);
    protect(r);
    for (int i = 0; i < n; i++) {
        long double s = 0;
        int cnt = 0;
        int m = rows ? nc : nr;
        for (int k = 0; k < m; k++) {
            double v = rows ? DBLS(d)[(int64_t)k * nr + i] : DBLS(d)[(int64_t)i * nr + k];
            if (isnan(v) && narm) continue;
            s += v;
            cnt++;
        }
        DBLS(r)[i] = mean ? (cnt ? (double)(s / cnt) : NAN) : (double)s;
    }
    Obj *dn = getattr(x, S_dimnames);
    if (dn != R_Nil && OBJS(dn)[rows ? 0 : 1] != R_Nil) setattr(r, S_names, OBJS(dn)[rows ? 0 : 1]);
    unprotect(2);
    return r;
}
BI(bi_rowSums) { return margin_sums(call, argc, argv, names, 1, 0); }
BI(bi_colSums) { return margin_sums(call, argc, argv, names, 0, 0); }
BI(bi_rowMeans) { return margin_sums(call, argc, argv, names, 1, 1); }
BI(bi_colMeans) { return margin_sums(call, argc, argv, names, 0, 1); }

Obj *as_matrix(Obj *x) {
    if (getattr(x, S_dim) != R_Nil) return x;
    if (inherits(x, "data.frame")) {
        int nc = (int)LEN(x);
        Obj *cols[nc ? nc : 1];
        for (int j = 0; j < nc; j++) cols[j] = OBJS(x)[j];
        Obj *r = bind(R_Nil, nc, cols, NULL, 0);
        protect(r);
        Obj *dn = mk_list(2);
        protect(dn);
        Obj *rn = getattr(x, S_rowNames);
        if (rn->type == T_STR) OBJS(dn)[0] = rn;
        OBJS(dn)[1] = getattr(x, S_names);
        setattr(r, S_dimnames, dn);
        unprotect(2);
        return r;
    }
    Obj *r = shallow_dup(x);
    protect(r);
    Obj *nm = getattr(x, S_names);
    r->attr = NULL;
    Obj *d = alloc_vec(T_INT, 2);
    INTS(d)[0] = (int)LEN(x);
    INTS(d)[1] = 1;
    setattr(r, S_dim, d);
    if (nm != R_Nil) {
        Obj *dn = mk_list(2);
        OBJS(dn)[0] = nm;
        setattr(r, S_dimnames, dn);
    }
    unprotect(1);
    return r;
}
BI(bi_as_matrix) { return as_matrix(argv[0]); }

BI(bi_diag) {
    Obj *x = argc ? argv[0] : mk_dbl(1);
    Obj *dim = getattr(x, S_dim);
    if (dim != R_Nil) {
        int nr = INTS(dim)[0], nc = INTS(dim)[1];
        int n = nr < nc ? nr : nc;
        Obj *r = alloc_vec(x->type, n);
        for (int i = 0; i < n; i++) {
            int64_t k = (int64_t)i * nr + i;
            if (x->type == T_DBL) DBLS(r)[i] = DBLS(x)[k]; else if (x->type == T_STR || x->type == T_LIST) OBJS(r)[i] = OBJS(x)[k]; else INTS(r)[i] = INTS(x)[k];
        }
        return r;
    }
    int n;
    Obj *vals;
    if (LEN(x) == 1 && argc < 2) { n = as_int1(x); vals = mk_dbl(1); }
    else { n = argc > 1 ? as_int1(argv[1]) : (int)LEN(x); vals = x; }
    protect(vals);
    Obj *v = coerce_vec(vals, T_DBL);
    protect(v);
    Obj *r = alloc_vec(T_DBL, (int64_t)n * n);
    protect(r);
    for (int i = 0; i < n; i++) DBLS(r)[(int64_t)i * n + i] = DBLS(v)[i % LEN(v)];
    Obj *d = alloc_vec(T_INT, 2);
    INTS(d)[0] = n;
    INTS(d)[1] = n;
    setattr(r, S_dim, d);
    unprotect(3);
    return r;
}

BI(bi_solve) {
    Obj *a = coerce_vec(argv[0], T_DBL);
    protect(a);
    Obj *dim = getattr(argv[0], S_dim);
    int n = dim != R_Nil ? INTS(dim)[0] : 1;
    if (dim != R_Nil && INTS(dim)[1] != n) rerror(call, "'a' (%d x %d) must be square", n, INTS(dim)[1]);
    int nb;
    Obj *b;
    if (argc > 1) {
        b = coerce_vec(argv[1], T_DBL);
        Obj *bd = getattr(argv[1], S_dim);
        nb = bd != R_Nil ? INTS(bd)[1] : 1;
    } else {
        b = alloc_vec(T_DBL, (int64_t)n * n);
        for (int i = 0; i < n; i++) DBLS(b)[(int64_t)i * n + i] = 1;
        nb = n;
    }
    protect(b);
    double *m = xmalloc(sizeof(double) * (size_t)n * (size_t)n);
    memcpy(m, DBLS(a), sizeof(double) * (size_t)n * (size_t)n);
    Obj *r = alloc_vec(T_DBL, (int64_t)n * nb);
    protect(r);
    memcpy(DBLS(r), DBLS(b), sizeof(double) * (size_t)n * (size_t)nb);
    double *x = DBLS(r);
    for (int c = 0; c < n; c++) {
        int p = c;
        for (int i = c + 1; i < n; i++) if (fabs(m[(int64_t)c * n + i]) > fabs(m[(int64_t)c * n + p])) p = i;
        if (fabs(m[(int64_t)c * n + p]) < 1e-300) { free(m); rerror(call, "Lapack routine dgesv: system is exactly singular"); }
        if (p != c) {
            for (int j = 0; j < n; j++) { double t = m[(int64_t)j * n + c]; m[(int64_t)j * n + c] = m[(int64_t)j * n + p]; m[(int64_t)j * n + p] = t; }
            for (int j = 0; j < nb; j++) { double t = x[(int64_t)j * n + c]; x[(int64_t)j * n + c] = x[(int64_t)j * n + p]; x[(int64_t)j * n + p] = t; }
        }
        for (int i = 0; i < n; i++) {
            if (i == c) continue;
            double f = m[(int64_t)c * n + i] / m[(int64_t)c * n + c];
            if (f == 0) continue;
            for (int j = c; j < n; j++) m[(int64_t)j * n + i] -= f * m[(int64_t)j * n + c];
            for (int j = 0; j < nb; j++) x[(int64_t)j * n + i] -= f * x[(int64_t)j * n + c];
        }
    }
    for (int i = 0; i < n; i++) {
        double d = m[(int64_t)i * n + i];
        for (int j = 0; j < nb; j++) x[(int64_t)j * n + i] /= d;
    }
    free(m);
    if (argc < 2 || getattr(argv[1], S_dim) != R_Nil) {
        Obj *d = alloc_vec(T_INT, 2);
        INTS(d)[0] = n;
        INTS(d)[1] = nb;
        setattr(r, S_dim, d);
    }
    unprotect(3);
    return r;
}

BI(bi_det) {
    Obj *a = coerce_vec(argv[0], T_DBL);
    Obj *dim = getattr(argv[0], S_dim);
    int n = INTS(dim)[0];
    double *m = xmalloc(sizeof(double) * (size_t)n * (size_t)n);
    memcpy(m, DBLS(a), sizeof(double) * (size_t)n * (size_t)n);
    double det = 1;
    for (int c = 0; c < n; c++) {
        int p = c;
        for (int i = c + 1; i < n; i++) if (fabs(m[(int64_t)c * n + i]) > fabs(m[(int64_t)c * n + p])) p = i;
        if (m[(int64_t)c * n + p] == 0) { free(m); return mk_dbl(0); }
        if (p != c) {
            for (int j = 0; j < n; j++) { double t = m[(int64_t)j * n + c]; m[(int64_t)j * n + c] = m[(int64_t)j * n + p]; m[(int64_t)j * n + p] = t; }
            det = -det;
        }
        det *= m[(int64_t)c * n + c];
        for (int i = c + 1; i < n; i++) {
            double f = m[(int64_t)c * n + i] / m[(int64_t)c * n + c];
            for (int j = c; j < n; j++) m[(int64_t)j * n + i] -= f * m[(int64_t)j * n + c];
        }
    }
    free(m);
    return mk_dbl(det);
}

BI(bi_aperm_dummy) { return argv[0]; }

// --- misc ---
BI(bi_nchar_type_dummy) { return R_Nil; }

BI(bi_interactive) { return mk_lgl(R_Interactive); }
BI(bi_commandArgs) {
    extern Obj *cmd_args;
    int trailing = argc > 0 && as_lgl1(argv[0]) == 1;
    if (!cmd_args) return alloc_vec(T_STR, 0);
    if (!trailing) return cmd_args;
    // after --args
    int64_t at = -1;
    for (int64_t i = 0; i < LEN(cmd_args); i++) if (!strcmp(CS(OBJS(cmd_args)[i]), "--args")) { at = i; break; }
    if (at < 0) return alloc_vec(T_STR, 0);
    Obj *r = alloc_vec(T_STR, LEN(cmd_args) - at - 1);
    for (int64_t i = at + 1; i < LEN(cmd_args); i++) OBJS(r)[i - at - 1] = OBJS(cmd_args)[i];
    return r;
}

BI(bi_quit) {
    int status = 0;
    for (int i = 0; i < argc; i++) {
        if (names && names[i] && !strcmp(names[i]->sym.name, "status")) status = as_int1(argv[i]);
        else if (i == 1) status = as_int1(argv[i]);
    }
    out_flush();
    exit(status);
}

BI(bi_options) {
    // options(digits = 4, ...) returns the old values invisibly
    if (argc == 0) {
        const char *n[] = {"digits", "scipen", "width", "warn", "OutDec"};
        Obj *v[] = {mk_int(opt_digits), mk_int(opt_scipen), mk_int(opt_width), mk_int(opt_warn), mk_str(".")};
        return mk_named_list(5, n, v);
    }
    Obj *old = mk_list(0);
    protect(old);
    Obj *oldn = alloc_vec(T_STR, 0);
    setattr(old, S_names, oldn);
    for (int i = 0; i < argc; i++) {
        const char *nm = names && names[i] ? names[i]->sym.name : NULL;
        Obj *v = argv[i];
        if (!nm) {
            if (v->type == T_LIST) {
                Obj *ln = getattr(v, S_names);
                for (int64_t k = 0; k < LEN(v); k++) {
                    Obj *av[1] = {OBJS(v)[k]};
                    Obj *nv[1] = {mk_sym(CS(OBJS(ln)[k]))};
                    bi_options(call, 1, av, nv, env);
                }
            } else if (v->type == T_STR) {
                // options("digits") query
                extern Obj *get_option(const char *);
                Obj *r = mk_list(LEN(v));
                protect(r);
                for (int64_t k = 0; k < LEN(v); k++) OBJS(r)[k] = get_option(CS(OBJS(v)[k]));
                setattr(r, S_names, v);
                unprotect(2);
                return r;
            }
            continue;
        }
        extern Obj *get_option(const char *);
        extern void set_option(const char *, Obj *);
        Obj *prev = get_option(nm);
        int64_t n = LEN(old);
        vec_setlen(old, n + 1);
        OBJS(old)[n] = prev;
        Obj *on = getattr(old, S_names);
        vec_setlen(on, n + 1);
        OBJS(on)[n] = mk_char(nm);
        set_option(nm, v);
    }
    unprotect(1);
    R_Visible = 0;
    return old;
}

static Obj *option_store;
Obj *get_option(const char *name);
void set_option(const char *name, Obj *v);
Obj *get_option(const char *name) {
    if (!strcmp(name, "digits")) return mk_int(opt_digits);
    if (!strcmp(name, "scipen")) return mk_int(opt_scipen);
    if (!strcmp(name, "width")) return mk_int(opt_width);
    if (!strcmp(name, "warn")) return mk_int(opt_warn);
    if (!strcmp(name, "OutDec")) return mk_str(".");
    if (!strcmp(name, "stringsAsFactors")) return mk_lgl(0);
    if (!option_store) return R_Nil;
    Obj *v = env_get(option_store, mk_sym(name));
    return v ? v : R_Nil;
}
void set_option(const char *name, Obj *v) {
    if (!strcmp(name, "digits")) { int d = as_int1(v); if (d < 1 || d > 22) rerror(R_Nil, "invalid 'digits' parameter, allowed 1...22"); opt_digits = d; return; }
    if (!strcmp(name, "scipen")) { opt_scipen = as_int1(v); return; }
    if (!strcmp(name, "width")) { opt_width = as_int1(v); return; }
    if (!strcmp(name, "warn")) { opt_warn = as_int1(v); return; }
    if (!option_store) option_store = mk_env(R_Empty);
    env_set(option_store, mk_sym(name), v);
}
BI(bi_getOption) {
    Obj *v = get_option(as_cstr1(argv[0]));
    if (v == R_Nil && argc > 1) return argv[1];
    return v;
}

BI(bi_nlevels) { Obj *l = getattr(argv[0], S_levels); return mk_int((int)r_length(l)); }

BI(bi_Negate_dummy) { return R_Nil; }

BI(bi_body_set_dummy) { return R_Nil; }

BI(bi_system_time) {
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    clock_t c0 = clock();
    force(argv[0]);
    clock_gettime(CLOCK_MONOTONIC, &b);
    clock_t c1 = clock();
    Obj *r = alloc_vec(T_DBL, 3);
    protect(r);
    DBLS(r)[0] = (double)(c1 - c0) / CLOCKS_PER_SEC;
    DBLS(r)[1] = 0;
    DBLS(r)[2] = (double)(b.tv_sec - a.tv_sec) + (b.tv_nsec - a.tv_nsec) / 1e9;
    Obj *nm = alloc_vec(T_STR, 3);
    OBJS(nm)[0] = mk_char("user.self");
    OBJS(nm)[1] = mk_char("sys.self");
    OBJS(nm)[2] = mk_char("elapsed");
    setattr(r, S_names, nm);
    setattr(r, S_class, mk_str("proc_time"));
    unprotect(1);
    return r;
}

BI(bi_gc) { gc_collect(); R_Visible = 0; return R_Nil; }

BI(bi_bitwAnd) { return mk_int(as_int1(argv[0]) & as_int1(argv[1])); }
BI(bi_bitwOr) { return mk_int(as_int1(argv[0]) | as_int1(argv[1])); }
BI(bi_bitwXor) { return mk_int(as_int1(argv[0]) ^ as_int1(argv[1])); }
BI(bi_bitwNot) { return mk_int(~as_int1(argv[0])); }
BI(bi_bitwShiftL) { return mk_int((int)((unsigned)as_int1(argv[0]) << as_int1(argv[1]))); }
BI(bi_bitwShiftR) { return mk_int((int)((unsigned)as_int1(argv[0]) >> as_int1(argv[1]))); }

BI(bi_lockBinding) { R_Visible = 0; return R_Nil; }

BI(bi_emptyenv_dummy) { return R_Nil; }

BI(bi_mk_function) {
    // as.function-like: make a closure from formals list, body, env
    Obj *formals = argv[0], *body = argv[1];
    Obj *e = argc > 2 ? argv[2] : env;
    Obj *fx = mk_lang(S_function, 3);
    protect(fx);
    Obj *f = shallow_dup(formals);
    for (int64_t i = 0; i < LEN(f); i++) if (OBJS(f)[i]->type == T_SYM && !OBJS(f)[i]->sym.name[0]) OBJS(f)[i] = R_Missing;
    OBJS(fx)[1] = f;
    OBJS(fx)[2] = body;
    OBJS(fx)[3] = R_Nil;
    Obj *r = mk_closure_pub(fx, e);
    unprotect(1);
    return r;
}

BI(bi_set_body) {
    Obj *f = argv[0];
    Obj *g = shallow_dup(f);
    g->clo.body = argv[argc - 1];
    g->clo.code = NULL;
    return g;
}
BI(bi_set_formals) {
    Obj *f = argv[0];
    Obj *g = shallow_dup(f);
    Obj *fl = shallow_dup(argv[argc - 1]);
    for (int64_t i = 0; i < LEN(fl); i++) if (OBJS(fl)[i]->type == T_SYM && !OBJS(fl)[i]->sym.name[0]) OBJS(fl)[i] = R_Missing;
    g->clo.formals = fl;
    g->clo.code = NULL;
    return g;
}

BI(bi_nargs_dummy) { return R_Nil; }

BI(bi_Vectorize) { return argv[0]; }

BI(bi_max_col_dummy) { return R_Nil; }

BI(bi_environment_assign_dummy) { return R_Nil; }

BI(bi_print) {
    // print(x, ...): S3 dispatch, else print.default
    if (argc < 1) rerror(call, "argument \"x\" is missing, with no default");
    Obj *x = argv[0];
    if (x->attr && get_class(x) != R_Nil) {
        Obj *r = dispatch_or_null("print", x, call, argc, argv, names, env);
        if (r) { R_Visible = 0; return x; }
        // toString/format methods
        Obj *fm = NULL;
        Obj *cls = get_class(x);
        for (int64_t i = 0; i < LEN(cls) && !fm; i++) {
            char nm[256];
            snprintf(nm, sizeof nm, "format.%s", CS(OBJS(cls)[i]));
            fm = find_fun_opt(mk_sym(nm), env);
            if (fm && fm->type != T_CLOS) fm = NULL;
        }
        if (fm) {
            Obj *s = call_fn1(fm, x);
            protect(s);
            print_default(s, env);
            unprotect(1);
            R_Visible = 0;
            return x;
        }
    }
    extern void print_default_digits(Obj *x, Obj *env, int digits, int quote);
    int digits = opt_digits, quote = 1;
    for (int i = 1; i < argc; i++) {
        if (!names || !names[i]) continue;
        if (!strcmp(names[i]->sym.name, "digits") && argv[i] != R_Nil) digits = as_int1(argv[i]);
        if (!strcmp(names[i]->sym.name, "quote")) quote = as_lgl1(argv[i]) != 0;
    }
    print_default_digits(x, env, digits, quote);
    R_Visible = 0;
    return x;
}

BI(bi_print_default) {
    extern void print_default_digits(Obj *x, Obj *env, int digits, int quote);
    int digits = opt_digits, quote = 1;
    for (int i = 1; i < argc; i++) {
        if (!names || !names[i]) continue;
        if (!strcmp(names[i]->sym.name, "digits") && argv[i] != R_Nil) digits = as_int1(argv[i]);
        if (!strcmp(names[i]->sym.name, "quote")) quote = as_lgl1(argv[i]) != 0;
    }
    Obj *x = argv[0];
    // print.default on a classed object shows the class attribute
    print_default_digits(x, env, digits, quote);
    R_Visible = 0;
    return x;
}

BI(bi_noquote_print) {
    extern void print_default_digits(Obj *x, Obj *env, int digits, int quote);
    Obj *x = shallow_dup(argv[0]);
    protect(x);
    setattr(x, S_class, R_Nil);
    print_default_digits(x, env, opt_digits, 0);
    unprotect(1);
    R_Visible = 0;
    return argv[0];
}

void builtins_init(void) {
#define SYM(v, s) v = mk_sym(s)
    SYM(S_names, "names"); SYM(S_dim, "dim"); SYM(S_dimnames, "dimnames"); SYM(S_class, "class");
    SYM(S_levels, "levels"); SYM(S_dots, "..."); SYM(S_value, "value"); SYM(S_tmp, "*tmp*");
    SYM(S_function, "function"); SYM(S_brace, "{"); SYM(S_paren, "("); SYM(S_if, "if"); SYM(S_for, "for");
    SYM(S_while, "while"); SYM(S_repeat, "repeat"); SYM(S_assign, "<-"); SYM(S_assign2, "<<-");
    SYM(S_eqassign, "="); SYM(S_bracket, "["); SYM(S_bracket2, "[["); SYM(S_dollar, "$"); SYM(S_at, "@");
    SYM(S_srcref, "srcref"); SYM(S_break, "break"); SYM(S_next, "next"); SYM(S_return, "return");
    SYM(S_rowNames, "row.names"); SYM(S_tsp, "tsp"); SYM(S_Generic, ".Generic"); SYM(S_Class, ".Class");
    SYM(S_GenericCallEnv, ".GenericCallEnv"); SYM(S_GenericDefEnv, ".GenericDefEnv"); SYM(S_Method, ".Method");
    SYM(S_comment, "comment"); SYM(S_call, "call"); SYM(S_message, "message"); SYM(S_minus, "-");
    SYM(S_plus, "+"); SYM(S_tilde, "~"); SYM(S_dotsym, "."); SYM(S_quote, "quote");
    def_builtin("quote", bi_quote, BI_SPECIAL);
    def_builtin("substitute", bi_substitute, BI_SPECIAL);
    def_builtin("deparse", bi_deparse, BI_EAGER);
    def_builtin("eval", bi_eval, BI_EAGER);
    def_builtin("evalq", bi_evalq, BI_SPECIAL);
    def_builtin("local", bi_local, BI_SPECIAL);
    def_builtin("parse", bi_parse, BI_EAGER);
    def_builtin("expression", bi_expression, BI_SPECIAL);
    def_builtin("body", bi_body, BI_EAGER);
    def_builtin("body<-", bi_set_body, BI_EAGER);
    def_builtin("formals", bi_formals, BI_EAGER);
    def_builtin("formals<-", bi_set_formals, BI_EAGER);
    def_builtin("args", bi_args, BI_EAGER);
    def_builtin("environment", bi_environment, BI_EAGER);
    def_builtin("environment<-", bi_set_environment, BI_EAGER);
    def_builtin("new.env", bi_new_env, BI_EAGER);
    def_builtin("globalenv", bi_globalenv, BI_EAGER);
    def_builtin("emptyenv", bi_emptyenv, BI_EAGER);
    def_builtin("baseenv", bi_baseenv, BI_EAGER);
    def_builtin("topenv", bi_topenv, BI_EAGER);
    def_builtin("parent.frame", bi_parent_frame, BI_EAGER);
    def_builtin("parent.env", bi_parent_env, BI_EAGER);
    def_builtin("parent.env<-", bi_set_parent_env, BI_EAGER);
    def_builtin("sys.call", bi_sys_call, BI_EAGER);
    def_builtin("sys.function", bi_sys_function, BI_EAGER);
    def_builtin("match.call", bi_match_call, BI_EAGER);
    def_builtin("match.arg", bi_match_arg, BI_SPECIAL);
    def_builtin("missing", bi_missing, BI_SPECIAL);
    def_builtin("nargs", bi_nargs, BI_EAGER);
    def_builtin("on.exit", bi_on_exit, BI_SPECIAL);
    def_builtin("Recall", bi_Recall, BI_EAGER);
    def_builtin("do.call", bi_do_call, BI_EAGER);
    def_builtin("invisible", bi_invisible, BI_EAGER);
    def_builtin("identity", bi_identity, BI_EAGER);
    def_builtin("force", bi_force, BI_EAGER);
    def_builtin("assign", bi_assign, BI_EAGER);
    def_builtin("get", bi_get, BI_EAGER);
    def_builtin("get0", bi_get0, BI_EAGER);
    def_builtin("mget", bi_mget, BI_EAGER);
    def_builtin("exists", bi_exists, BI_EAGER);
    def_builtin("rm", bi_rm, BI_SPECIAL);
    def_builtin("remove", bi_rm, BI_SPECIAL);
    def_builtin("ls", bi_ls, BI_EAGER);
    def_builtin("objects", bi_ls, BI_EAGER);
    def_builtin("environmentName", bi_environmentName, BI_EAGER);
    def_builtin("Sys.time", bi_sys_time, BI_EAGER);
    def_builtin("proc.time", bi_proc_time, BI_EAGER);
    def_builtin("Sys.sleep", bi_Sys_sleep, BI_EAGER);
    def_builtin("Sys.getenv", bi_Sys_getenv, BI_EAGER);
    def_builtin("Sys.setenv", bi_Sys_setenv, BI_EAGER);
    def_builtin("system.time", bi_system_time, BI_SPECIAL);
    def_builtin("typeof", bi_typeof, BI_EAGER);
    def_builtin("mode", bi_mode, BI_EAGER);
    def_builtin("storage.mode", bi_typeof, BI_EAGER);
    def_builtin("class", bi_class, BI_EAGER);
    def_builtin("oldClass", bi_oldClass, BI_EAGER);
    def_builtin("class<-", bi_set_class, BI_EAGER);
    def_builtin("oldClass<-", bi_set_class, BI_EAGER);
    def_builtin("unclass", bi_unclass, BI_EAGER);
    def_builtin("inherits", bi_inherits, BI_EAGER);
    def_builtin("is.null", bi_is_null, BI_EAGER);
    def_builtin("is.numeric", bi_is_numeric, BI_EAGER);
    def_builtin("is.character", bi_is_character, BI_EAGER);
    def_builtin("is.logical", bi_is_logical, BI_EAGER);
    def_builtin("is.integer", bi_is_integer, BI_EAGER);
    def_builtin("is.double", bi_is_double, BI_EAGER);
    def_builtin("is.list", bi_is_list, BI_EAGER);
    def_builtin("is.function", bi_is_function, BI_EAGER);
    def_builtin("is.environment", bi_is_environment, BI_EAGER);
    def_builtin("is.factor", bi_is_factor, BI_EAGER);
    def_builtin("is.symbol", bi_is_symbol, BI_EAGER);
    def_builtin("is.name", bi_is_symbol, BI_EAGER);
    def_builtin("is.call", bi_is_call, BI_EAGER);
    def_builtin("is.atomic", bi_is_atomic, BI_EAGER);
    def_builtin("is.primitive", bi_is_primitive, BI_EAGER);
    def_builtin("is.language", bi_is_language, BI_EAGER);
    def_builtin("is.matrix", bi_is_matrix, BI_EAGER);
    def_builtin("is.array", bi_is_array, BI_EAGER);
    def_builtin("is.data.frame", bi_is_data_frame, BI_EAGER);
    def_builtin("is.object", bi_is_object, BI_EAGER);
    def_builtin("is.vector", bi_is_vector, BI_EAGER);
    def_builtin("is.na", bi_is_na, BI_EAGER | 16);
    def_builtin("is.nan", bi_is_nan, BI_EAGER);
    def_builtin("is.finite", bi_is_finite, BI_EAGER);
    def_builtin("is.infinite", bi_is_infinite, BI_EAGER);
    def_builtin("anyNA", bi_anyNA, BI_EAGER);
    def_builtin("as.numeric", bi_as_numeric, BI_EAGER | 16);
    def_builtin("as.double", bi_as_numeric, BI_EAGER | 16);
    def_builtin("as.integer", bi_as_integer, BI_EAGER | 16);
    def_builtin("as.logical", bi_as_logical, BI_EAGER | 16);
    def_builtin("as.character", bi_as_character, BI_EAGER | 16);
    def_builtin("as.list", bi_as_list, BI_EAGER | 16);
    def_builtin("as.vector", bi_as_vector, BI_EAGER | 16);
    def_builtin("as.function", bi_as_function, BI_EAGER);
    def_builtin("as.environment", bi_as_environment, BI_EAGER);
    def_builtin("as.name", bi_as_name, BI_EAGER);
    def_builtin("as.symbol", bi_as_name, BI_EAGER);
    def_builtin("as.call", bi_as_call, BI_EAGER);
    def_builtin("call", bi_call, BI_EAGER);
    def_builtin("c", bi_c, BI_EAGER | 16);
    def_builtin("vector", bi_vector, BI_EAGER);
    def_builtin("logical", bi_logical, BI_EAGER);
    def_builtin("integer", bi_integer, BI_EAGER);
    def_builtin("numeric", bi_numeric, BI_EAGER);
    def_builtin("double", bi_numeric, BI_EAGER);
    def_builtin("character", bi_character, BI_EAGER);
    def_builtin("list", bi_list, BI_EAGER);
    def_builtin("length", bi_length, BI_EAGER | 16);
    def_builtin("length<-", bi_set_length, BI_EAGER);
    def_builtin("names", bi_names, BI_EAGER);
    def_builtin("names<-", bi_set_names, BI_EAGER);
    def_builtin("attr", bi_attr, BI_EAGER);
    def_builtin("attr<-", bi_set_attr, BI_EAGER);
    def_builtin("attributes", bi_attributes, BI_EAGER);
    def_builtin("attributes<-", bi_set_attributes, BI_EAGER);
    def_builtin("structure", bi_structure, BI_EAGER);
    def_builtin("levels", bi_levels, BI_EAGER);
    def_builtin("levels<-", bi_set_levels, BI_EAGER);
    def_builtin("nlevels", bi_nlevels, BI_EAGER);
    def_builtin("dim", bi_dim, BI_EAGER);
    def_builtin("dim<-", bi_set_dim, BI_EAGER);
    def_builtin("dimnames", bi_dimnames, BI_EAGER);
    def_builtin("dimnames<-", bi_set_dimnames, BI_EAGER);
    def_builtin("unlist", bi_unlist, BI_EAGER);
    def_builtin("rev", bi_rev, BI_EAGER | 16);
    def_builtin("seq_len", bi_seq_len, BI_EAGER);
    def_builtin("seq_along", bi_seq_along, BI_EAGER);
    def_builtin(":", bi_colon, BI_EAGER);
    def_builtin("seq", bi_seq, BI_EAGER | 16);
    def_builtin("seq.int", bi_seq, BI_EAGER);
    def_builtin("rep", bi_rep, BI_EAGER);
    def_builtin("rep.int", bi_rep, BI_EAGER);
    def_builtin("rep_len", bi_rep_len, BI_EAGER);
    def_builtin("which", bi_which, BI_EAGER);
    def_builtin("which.max", bi_which_max, BI_EAGER);
    def_builtin("which.min", bi_which_min, BI_EAGER);
    def_builtin("match", bi_match, BI_EAGER);
    def_builtin("%in%", bi_in, BI_EAGER);
    def_builtin("duplicated", bi_duplicated, BI_EAGER);
    def_builtin("unique", bi_unique, BI_EAGER | 16);
    def_builtin("anyDuplicated", bi_anyDuplicated, BI_EAGER);
    def_builtin("tabulate", bi_tabulate, BI_EAGER);
    def_builtin("identical", bi_identical, BI_EAGER);
    def_builtin("switch", bi_switch, BI_SPECIAL);
    def_builtin("[", bi_subset, BI_EAGER | 16);
    def_builtin("[[", bi_subset2, BI_EAGER | 16);
    def_builtin("$", bi_dollar, BI_EAGER);
    def_builtin("@", bi_dollar, BI_EAGER);
    def_builtin("[<-", bi_subassign, BI_EAGER | 16);
    def_builtin("[[<-", bi_subassign2, BI_EAGER | 16);
    def_builtin("$<-", bi_dollar_assign, BI_EAGER);
    def_builtin("lapply", bi_lapply, BI_EAGER);
    def_builtin("vapply", bi_vapply, BI_EAGER);
    def_builtin("simplify2array", bi_simplify2array, BI_EAGER);
    def_builtin("matrix", bi_matrix, BI_EAGER);
    def_builtin("array", bi_array, BI_EAGER);
    def_builtin("t", bi_t, BI_EAGER | 16);
    def_builtin("%*%", bi_matmul, BI_EAGER);
    def_builtin("cbind", bi_cbind, BI_EAGER);
    def_builtin("rbind", bi_rbind, BI_EAGER);
    def_builtin("rowSums", bi_rowSums, BI_EAGER);
    def_builtin("colSums", bi_colSums, BI_EAGER);
    def_builtin("rowMeans", bi_rowMeans, BI_EAGER);
    def_builtin("colMeans", bi_colMeans, BI_EAGER);
    def_builtin("as.matrix", bi_as_matrix, BI_EAGER | 16);
    def_builtin("diag", bi_diag, BI_EAGER);
    def_builtin("solve", bi_solve, BI_EAGER);
    def_builtin("det", bi_det, BI_EAGER);
    def_builtin("interactive", bi_interactive, BI_EAGER);
    def_builtin("commandArgs", bi_commandArgs, BI_EAGER);
    def_builtin("quit", bi_quit, BI_EAGER);
    def_builtin("q", bi_quit, BI_EAGER);
    def_builtin("options", bi_options, BI_EAGER);
    def_builtin("getOption", bi_getOption, BI_EAGER);
    def_builtin("gc", bi_gc, BI_EAGER);
    def_builtin("bitwAnd", bi_bitwAnd, BI_EAGER);
    def_builtin("bitwOr", bi_bitwOr, BI_EAGER);
    def_builtin("bitwXor", bi_bitwXor, BI_EAGER);
    def_builtin("bitwNot", bi_bitwNot, BI_EAGER);
    def_builtin("bitwShiftL", bi_bitwShiftL, BI_EAGER);
    def_builtin("bitwShiftR", bi_bitwShiftR, BI_EAGER);
    def_builtin("lockBinding", bi_lockBinding, BI_EAGER);
    def_builtin("unlockBinding", bi_lockBinding, BI_EAGER);
    def_builtin(".mkfunction", bi_mk_function, BI_EAGER);
    def_builtin("Vectorize", bi_Vectorize, BI_EAGER);
    def_builtin("print", bi_print, BI_EAGER);
    def_builtin("print.default", bi_print_default, BI_EAGER);
    def_builtin("print.noquote", bi_noquote_print, BI_EAGER);
}
