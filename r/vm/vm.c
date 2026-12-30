// The virtual machine: runs bytecode, calls closures and builtins, forces
// promises, and dispatches S3 methods.
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "r.h"
#include "bc.h"

Obj **vm_stack;
int vm_sp, vm_cap;
Ctx *ctx_top;
int R_Visible = 1;
int in_assign;
int R_NoDispatch;
Obj *cur_call;
static int eval_depth;

#define MAX_DEPTH 5000

// The stack never moves: builtins keep pointers to their arguments on it.
#define VM_STACK_SIZE (1 << 19)
static inline void push(Obj *o) {
    if (vm_sp >= VM_STACK_SIZE - 16) { vm_sp = VM_STACK_SIZE / 2; rerror(R_Nil, "node stack overflow"); }
    vm_stack[vm_sp++] = o;
}
int vm_depth_get(void);
void vm_depth_set(int d);
int vm_depth_get(void) { return eval_depth; }
void vm_depth_set(int d) { eval_depth = d; }

int is_function(Obj *o) { return o->type == T_CLOS || o->type == T_BUILTIN; }

static Obj *vm_run(Obj *code, Obj *env, int is_body);

// --- promises and variables ---
Obj *force(Obj *p) {
    if (p->type != T_PROM) return p;
    if (p->prom.value) return p->prom.value;
    if (p->flags & F_FORCING)
        rerror(R_Nil, "promise already under evaluation: recursive default argument reference or earlier problems?");
    p->flags |= F_FORCING;
    Obj *v;
    Obj *e = p->prom.expr;
    int saved_assign = in_assign;
    in_assign = 0;
    if (p->prom.code) v = vm_run(p->prom.code, p->prom.env, 0);
    else if (e->type == T_SYM) v = get_var(e, p->prom.env);
    else if (e->type == T_LANG) {
        Obj *code = compile_expr(e, NULL);
        p->prom.code = code;
        v = vm_run(code, p->prom.env, 0);
    } else v = e;
    in_assign = saved_assign;
    p->flags &= (uint8_t)~F_FORCING;
    if (v->named < 2) v->named = 2;
    p->prom.value = v;
    p->prom.env = NULL;
    return v;
}

static _Noreturn void missing_arg_error(Obj *sym) {
    rerror(R_Nil, "argument \"%s\" is missing, with no default", sym->sym.name);
}

Obj *get_var(Obj *sym, Obj *env) {
    Obj *v = env_lookup(env, sym, NULL);
    if (!v) {
        if (sym->sym.name[0] == '.' && sym->sym.name[1] == '.' && sym->sym.name[2] >= '0' && sym->sym.name[2] <= '9') {
            int k = atoi(sym->sym.name + 2);
            Obj *d = env_lookup(env, S_dots, NULL);
            if (d && d->type == T_DOTS && k >= 1 && k <= LEN(d)) return force(OBJS(d)[k - 1]);
            rerror(R_Nil, "the ... list does not contain %d elements", k);
        }
        rerror(R_Nil, "object '%s' not found", sym->sym.name);
    }
    if (v->type == T_PROM) v = force(v);
    if (v == R_Missing) missing_arg_error(sym);
    return v;
}

Obj *find_fun_opt(Obj *sym, Obj *env) {
    for (Obj *e = env; e && e != R_Empty; e = e->env.parent) {
        Obj *v;
        if (e == R_Base) v = sym->sym.value;
        else v = env_get(e, sym);
        if (!v) continue;
        if (v->type == T_PROM) v = force(v);
        if (is_function(v)) return v;
    }
    return NULL;
}

Obj *find_fun(Obj *sym, Obj *env) {
    Obj *f = find_fun_opt(sym, env);
    if (!f) rerror(R_Nil, "could not find function \"%s\"", sym->sym.name);
    return f;
}

Ctx *fun_ctx(Obj *env) {
    for (Ctx *c = ctx_top; c; c = c->prev)
        if (c->kind == CTX_FUN && c->env == env) return c;
    return NULL;
}

// --- argument matching ---
static int partial_match(const char *formal, const char *given) {
    size_t n = strlen(given);
    return strncmp(formal, given, n) == 0;
}

static void unused_args_error(Obj *call, Obj *args, int *used, int n) {
    Buf b = {0};
    int cnt = 0;
    for (int i = 0; i < n; i++) if (!used[i]) cnt++;
    buf_puts(&b, cnt > 1 ? "unused arguments (" : "unused argument (");
    int first = 1;
    for (int i = 0; i < n; i++) {
        if (used[i]) continue;
        if (!first) buf_puts(&b, ", ");
        first = 0;
        Obj *a = OBJS(args)[i];
        if (args->v.tags && args->v.tags[i]) buf_printf(&b, "%s = ", args->v.tags[i]->sym.name);
        Obj *ex = a->type == T_PROM ? a->prom.expr : a;
        char *d = deparse_str(ex);
        buf_puts(&b, d);
        free(d);
    }
    buf_puts(&b, ")");
    char *msg = xstrdup(b.s);
    buf_free(&b);
    rerror(call, "%s", msg);
}

// Bind args (a DOTS list) to the formals of fn in env
static void match_closure_args(Obj *call, Obj *fn, Obj *args, Obj *env) {
    Obj *formals = fn->clo.formals;
    Obj *fnames = getattr(formals, S_names);
    int nf = (int)LEN(formals), na = (int)LEN(args);
    Obj *matched[nf ? nf : 1];
    int used[na ? na : 1];
    int dots = -1;
    for (int i = 0; i < nf; i++) {
        matched[i] = NULL;
        if (!strcmp(CS(OBJS(fnames)[i]), "...")) dots = i;
    }
    for (int j = 0; j < na; j++) used[j] = 0;
    Obj **tags = args->v.tags;
    // exact
    if (tags) for (int j = 0; j < na; j++) {
        if (!tags[j]) continue;
        const char *t = tags[j]->sym.name;
        for (int i = 0; i < nf; i++) {
            if (i == dots) continue;
            if (!strcmp(CS(OBJS(fnames)[i]), t)) {
                if (matched[i]) rerror(call, "formal argument \"%s\" matched by multiple actual arguments", t);
                matched[i] = OBJS(args)[j];
                used[j] = 1;
                break;
            }
        }
    }
    // partial (only formals before ...)
    if (tags) for (int j = 0; j < na; j++) {
        if (!tags[j] || used[j] || !tags[j]->sym.name[0]) continue;
        const char *t = tags[j]->sym.name;
        int found = -1;
        for (int i = 0; i < nf && (dots < 0 || i < dots); i++) {
            if (matched[i]) continue;
            if (partial_match(CS(OBJS(fnames)[i]), t)) {
                if (found >= 0) rerror(call, "argument %d matches multiple formal arguments", j + 1);
                found = i;
            }
        }
        if (found >= 0) { matched[found] = OBJS(args)[j]; used[j] = 1; }
    }
    // positional
    int fi = 0;
    for (int j = 0; j < na; j++) {
        if (used[j] || (tags && tags[j])) continue;
        while (fi < nf && (matched[fi] || fi == dots)) {
            if (fi == dots) break;
            fi++;
        }
        if (fi < nf && fi != dots) { matched[fi] = OBJS(args)[j]; used[j] = 1; fi++; }
        else break;
    }
    // the rest goes to ...
    if (dots >= 0) {
        int cnt = 0;
        for (int j = 0; j < na; j++) if (!used[j]) cnt++;
        Obj *d = alloc_vec(T_DOTS, cnt);
        d->v.tags = calloc((size_t)(cnt ? cnt : 1), sizeof(Obj *));
        int k = 0;
        for (int j = 0; j < na; j++) if (!used[j]) {
            OBJS(d)[k] = OBJS(args)[j];
            d->v.tags[k] = tags ? tags[j] : NULL;
            used[j] = 1;
            k++;
        }
        env_set(env, S_dots, d);
    } else {
        for (int j = 0; j < na; j++) if (!used[j]) unused_args_error(call, args, used, na);
    }
    // defaults
    Obj *code = fn->clo.code;
    for (int i = 0; i < nf; i++) {
        if (i == dots) continue;
        Obj *sym = mk_sym(CS(OBJS(fnames)[i]));
        Obj *v = matched[i];
        if (!v || v == R_Missing) {
            Obj *def = OBJS(formals)[i];
            if (def == R_Missing) v = R_Missing;
            else if (def->type == T_LANG || def->type == T_SYM) {
                Obj *dc = code && LEN(code) > i + 1 ? OBJS(code)[i + 1] : R_Nil;
                v = mk_prom(def, dc == R_Nil ? NULL : dc, env);
                v->flags |= F_ISSUE;
            } else {
                v = mk_prom(def, NULL, env);
                v->flags |= F_ISSUE;
            }
        }
        env_set(env, sym, v);
    }
}

static void run_onexit(Ctx *c) {
    if (!c->onexit || c->onexit == R_Nil || c->busy_onexit) return;
    Obj *ex = c->onexit;
    c->onexit = NULL;
    c->busy_onexit = 1;
    int vis = R_Visible;
    for (int64_t i = 0; i < LEN(ex); i++) eval(OBJS(ex)[i], c->env);
    R_Visible = vis;
}

_Noreturn void jump_to_ctx(Ctx *target, Obj *val) {
    // run on.exit code of the functions being left
    while (ctx_top && ctx_top != target) {
        Ctx *c = ctx_top;
        if ((c->kind == CTX_FUN || c->kind == CTX_CATCH) && c->onexit) {
            vm_sp = c->sp;
            protect_reset(c->ph);
            Obj *saved = val;
            protect(saved);
            run_onexit(c);
            unprotect(1);
        }
        ctx_top = c->prev;
    }
    target->retval = val;
    vm_sp = target->sp;
    protect_reset(target->ph);
    longjmp(target->jb, 1);
}

static void ensure_code(Obj *fn) {
    if (fn->clo.code) return;
    Obj *formals = fn->clo.formals;
    int nf = (int)LEN(formals);
    Obj *list = mk_list(nf + 1);
    protect(list);
    OBJS(list)[0] = compile_fun(fn->clo.body);
    for (int i = 0; i < nf; i++) {
        Obj *d = OBJS(formals)[i];
        if (d->type == T_LANG) OBJS(list)[i + 1] = compile_expr(d, NULL);
    }
    fn->clo.code = list;
    unprotect(1);
}

Obj *apply_closure(Obj *call, Obj *fn, Obj *args, Obj *callenv, Obj *suppliedvars) {
    if (++eval_depth > MAX_DEPTH) {
        eval_depth = 0;
        rerror(call, "evaluation nested too deeply: infinite recursion / options(expressions=)?");
    }
    ensure_code(fn);
    Obj *env = mk_env(fn->clo.env);
    protect(env);
    Ctx c;
    memset(&c, 0, sizeof c);
    c.kind = CTX_FUN;
    c.call = call;
    c.fn = fn;
    c.env = env;
    c.callenv = callenv;
    c.sysparent = callenv;
    c.promargs = args;
    c.sp = vm_sp;
    c.ph = protect_height() - 1;
    c.prev = ctx_top;
    ctx_top = &c;
    match_closure_args(call, fn, args, env);
    if (suppliedvars) {
        for (int i = 0; i < suppliedvars->env.cap; i++)
            if (suppliedvars->env.keys[i] && !env_get(env, suppliedvars->env.keys[i]))
                env_set(env, suppliedvars->env.keys[i], suppliedvars->env.vals[i]);
    }
    int depth = eval_depth;
    Obj *r;
    if (setjmp(c.jb)) {
        eval_depth = depth;
        r = c.retval;
    } else {
        r = vm_run(OBJS(fn->clo.code)[0], env, 1);
    }
    if (c.onexit) {
        protect(r);
        int vis = R_Visible;
        run_onexit(&c);
        R_Visible = vis;
        unprotect(1);
    }
    ctx_top = c.prev;
    protect_reset(c.ph);
    eval_depth--;
    return r;
}

// a DOTS list of values from argv/names
static Obj *values_to_args(int argc, Obj **argv, Obj **names) {
    Obj *d = alloc_vec(T_DOTS, argc);
    d->v.tags = calloc((size_t)(argc ? argc : 1), sizeof(Obj *));
    for (int i = 0; i < argc; i++) {
        OBJS(d)[i] = argv[i];
        if (argv[i]->named < 2) argv[i]->named = 2;
        d->v.tags[i] = names ? names[i] : NULL;
    }
    return d;
}

static Obj *call_builtin(Obj *fn, Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    Obj *saved = cur_call;
    cur_call = call;
    Obj *r = fn->bi.fn(call, argc, argv, names, env);
    cur_call = saved;
    return r;
}

// group generics for operators: Ops
static int is_ops_name(const char *n) {
    static const char *ops[] = {"+", "-", "*", "/", "^", "%%", "%/%", "==", "!=", "<", ">", "<=", ">=", "&", "|", "!"};
    for (int i = 0; i < ARRLEN(ops); i++) if (!strcmp(ops[i], n)) return 1;
    return 0;
}
static int is_math_name(const char *n) {
    static const char *m[] = {"abs", "sign", "sqrt", "floor", "ceiling", "trunc", "round", "signif", "exp", "log",
                              "expm1", "log1p", "cos", "sin", "tan", "cumsum", "cumprod", "cummax", "cummin"};
    for (int i = 0; i < ARRLEN(m); i++) if (!strcmp(m[i], n)) return 1;
    return 0;
}
static int is_summary_name(const char *n) {
    static const char *m[] = {"sum", "prod", "max", "min", "range", "any", "all"};
    for (int i = 0; i < ARRLEN(m); i++) if (!strcmp(m[i], n)) return 1;
    return 0;
}

static Obj *lookup_method(const char *generic, const char *cls, Obj *env, Obj *defenv) {
    char name[512];
    snprintf(name, sizeof name, "%s.%s", generic, cls);
    Obj *sym = mk_sym(name);
    Obj *f = find_fun_opt(sym, env);
    if (!f && defenv) f = find_fun_opt(sym, defenv);
    if (!f) f = find_fun_opt(sym, R_Global);
    return f;
}

static Obj *dispatch_vars(const char *generic, Obj *classes, int64_t from, Obj *callenv, Obj *defenv, Obj *method) {
    Obj *vars = mk_env(R_Empty);
    protect(vars);
    env_set(vars, S_Generic, mk_str(generic));
    Obj *rest = alloc_vec(T_STR, LEN(classes) - from);
    for (int64_t i = from; i < LEN(classes); i++) OBJS(rest)[i - from] = OBJS(classes)[i];
    env_set(vars, S_Class, rest);
    env_set(vars, S_GenericCallEnv, callenv);
    env_set(vars, S_GenericDefEnv, defenv ? defenv : R_Global);
    env_set(vars, S_Method, method);
    unprotect(1);
    return vars;
}

// call an internal generic's S3 method, if the object has a class with one
Obj *dispatch_or_null(const char *generic, Obj *obj, Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    if (R_NoDispatch) return NULL;
    Obj *cls = get_class(obj);
    if (cls == R_Nil) return NULL;
    for (int64_t i = 0; i < LEN(cls); i++) {
        Obj *m = lookup_method(generic, CS(OBJS(cls)[i]), env, NULL);
        if (m && m->type == T_CLOS) {
            Obj *args = values_to_args(argc, argv, names);
            protect(args);
            Obj *vars = dispatch_vars(generic, cls, i, env, R_Global, m);
            protect(vars);
            Obj *r = apply_closure(call, m, args, env, vars);
            unprotect(2);
            return r;
        }
        if (m && m->type == T_BUILTIN) return apply_fn(m, call, argc, argv, names, env);
    }
    return NULL;
}

Obj *dispatch_ops(const char *op, Obj *call, int argc, Obj **argv, Obj *env, int *done) {
    *done = 0;
    if (R_NoDispatch) return NULL;
    Obj *m = NULL, *cls = NULL;
    int64_t at = 0;
    for (int k = 0; k < argc && !m; k++) {
        Obj *c = get_class(argv[k]);
        if (c == R_Nil) continue;
        for (int64_t i = 0; i < LEN(c) && !m; i++) {
            m = lookup_method(op, CS(OBJS(c)[i]), env, NULL);
            if (!m) m = lookup_method("Ops", CS(OBJS(c)[i]), env, NULL);
            if (m && m->type != T_CLOS) m = NULL;
            if (m) { cls = c; at = i; }
        }
    }
    if (!m) return NULL;
    Obj *args = values_to_args(argc, argv, NULL);
    protect(args);
    Obj *vars = dispatch_vars(op, cls, at, env, R_Global, m);
    protect(vars);
    Obj *r = apply_closure(call, m, args, env, vars);
    unprotect(2);
    *done = 1;
    return r;
}

static Obj *apply_builtin_values(Obj *fn, Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    if (!R_NoDispatch && argc > 0) {
        const char *nm = fn->bi.name;
        int any = 0;
        for (int i = 0; i < argc && i < 2; i++) if (argv[i]->attr && get_class(argv[i]) != R_Nil) any = 1;
        if (any) {
            int done;
            if (is_ops_name(nm) && argc <= 2) {
                Obj *r = dispatch_ops(nm, call, argc, argv, env, &done);
                if (done) return r;
            } else if (argv[0]->attr && get_class(argv[0]) != R_Nil) {
                if (fn->bi.kind & 16) {
                    Obj *r = dispatch_or_null(nm, argv[0], call, argc, argv, names, env);
                    if (r) return r;
                }
                if (is_math_name(nm)) {
                    Obj *c = get_class(argv[0]);
                    for (int64_t i = 0; i < LEN(c); i++) {
                        Obj *m = lookup_method("Math", CS(OBJS(c)[i]), env, NULL);
                        if (m && m->type == T_CLOS) {
                            Obj *args = values_to_args(argc, argv, names);
                            protect(args);
                            Obj *vars = dispatch_vars(nm, c, i, env, R_Global, m);
                            protect(vars);
                            Obj *r = apply_closure(call, m, args, env, vars);
                            unprotect(2);
                            return r;
                        }
                    }
                }
                if (is_summary_name(nm)) {
                    Obj *c = get_class(argv[0]);
                    for (int64_t i = 0; i < LEN(c); i++) {
                        Obj *m = lookup_method(nm, CS(OBJS(c)[i]), env, NULL);
                        if (!m) m = lookup_method("Summary", CS(OBJS(c)[i]), env, NULL);
                        if (m && m->type == T_CLOS) {
                            Obj *args = values_to_args(argc, argv, names);
                            protect(args);
                            Obj *vars = dispatch_vars(nm, c, i, env, R_Global, m);
                            protect(vars);
                            Obj *r = apply_closure(call, m, args, env, vars);
                            unprotect(2);
                            return r;
                        }
                    }
                }
            }
        }
    }
    R_NoDispatch = 0;
    return call_builtin(fn, call, argc, argv, names, env);
}

// fn applied to forced values
Obj *apply_fn(Obj *fn, Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    if (fn->type == T_BUILTIN) {
        if ((fn->bi.kind & 15) == BI_SPECIAL) return call_builtin(fn, call, argc, argv, names, env);
        R_Visible = 1;
        return apply_builtin_values(fn, call, argc, argv, names, env);
    }
    if (fn->type != T_CLOS) rerror(call, "attempt to apply non-function");
    Obj *args = values_to_args(argc, argv, names);
    protect(args);
    R_Visible = 1;
    Obj *r = apply_closure(call, fn, args, env, NULL);
    unprotect(1);
    return r;
}

static Obj *fake_call(Obj *fn, int argc) {
    Obj *c = mk_lang(fn->type == T_BUILTIN ? mk_sym(fn->bi.name) : mk_sym("FUN"), argc);
    for (int i = 0; i < argc; i++) OBJS(c)[i + 1] = mk_sym("X");
    return c;
}

Obj *call_fn(Obj *fn, int argc, Obj **argv, Obj **names) {
    Obj *call = fake_call(fn, argc);
    protect(call);
    Obj *r = apply_fn(fn, call, argc, argv, names, R_Global);
    unprotect(1);
    return r;
}
Obj *call_fn1(Obj *fn, Obj *a) { Obj *v[1] = {a}; return call_fn(fn, 1, v, NULL); }
Obj *call_fn2(Obj *fn, Obj *a, Obj *b) { Obj *v[2] = {a, b}; return call_fn(fn, 2, v, NULL); }

// build the arguments of a call site: promises for closures and specials
static Obj *promise_args(Obj *site, Obj *env) {
    Obj *call = OBJS(site)[0];
    int n = (int)LEN(site) - 1;
    Obj *d = alloc_vec(T_DOTS, 0);
    d->v.tags = calloc(4, sizeof(Obj *));
    d->v.cap = 0;
    protect(d);
    for (int i = 1; i <= n; i++) {
        Obj *t = OBJS(site)[i];
        if (t == S_dots) {
            Obj *dots = env_lookup(env, S_dots, NULL);
            if (!dots) rerror(call, "'...' used in an incorrect context");
            if (dots->type != T_DOTS) continue;
            for (int64_t k = 0; k < LEN(dots); k++) {
                int64_t m = LEN(d);
                vec_reserve(d, m + 1);
                d->v.len = m + 1;
                OBJS(d)[m] = OBJS(dots)[k];
                d->v.tags[m] = dots->v.tags ? dots->v.tags[k] : NULL;
            }
            continue;
        }
        Obj *v;
        if (t == R_Missing) v = R_Missing;
        else if (t->type == T_SYM) v = mk_prom(t, NULL, env);
        else if (t->type == T_CODE) v = mk_prom(OBJS(call)[i], t, env);
        else v = t;
        int64_t m = LEN(d);
        vec_reserve(d, m + 1);
        d->v.len = m + 1;
        OBJS(d)[m] = v;
        d->v.tags[m] = call->v.tags ? call->v.tags[i] : NULL;
    }
    unprotect(1);
    return d;
}

static Obj *mk_closure(Obj *fnexpr, Obj *env) {
    Obj *f = alloc_obj(T_CLOS);
    f->clo.formals = OBJS(fnexpr)[1];
    f->clo.body = OBJS(fnexpr)[2];
    f->clo.env = env;
    f->clo.src = LEN(fnexpr) > 3 ? OBJS(fnexpr)[3] : R_Nil;
    return f;
}

static Obj *lgl_scalar(Obj *x, Obj *call, const char *op) {
    (void)op;
    if (x->type != T_LGL && x->type != T_INT && x->type != T_DBL && x->type != T_STR)
        rerror(call, "invalid 'x' type in 'x %s y'", op);
    if (LEN(x) != 1) {
        if (LEN(x) == 0) rerror(call, "invalid 'x' type in 'x %s y'", op);
        rerror(call, "'length = %lld' in coercion to 'logical(1)'", (long long)LEN(x));
    }
    return x;
}

static void set_var(Obj *env, Obj *sym, Obj *val) {
    Obj *old = env_get(env, sym);
    if (old != val && val->named < 2) val->named++;
    if (env->flags & F_LOCKED) rerror(R_Nil, "cannot change value of locked binding for '%s'", sym->sym.name);
    env_set(env, sym, val);
}

static Obj *vm_run(Obj *code, Obj *env, int is_body) {
    protect(code);
    protect(env);
    int base = vm_sp;
    int32_t *ins = code->code.ins;
    Obj **K = OBJS(code->code.consts);
    int pc = 0;
    for (;;) {
        if (gc_pending) gc_collect();
        switch (ins[pc++]) {
        case OP_CONST: push(K[ins[pc++]]); R_Visible = 1; break;
        case OP_NULL: push(R_Nil); R_Visible = 1; break;
        case OP_GETVAR: {
            Obj *sym = K[ins[pc++]];
            push(get_var(sym, env));
            R_Visible = 1;
            break;
        }
        case OP_GETFUN: push(find_fun(K[ins[pc++]], env)); break;
        case OP_SETVAR: {
            Obj *sym = K[ins[pc++]];
            set_var(env, sym, vm_stack[vm_sp - 1]);
            R_Visible = 0;
            break;
        }
        case OP_SETVAR2: {
            Obj *sym = K[ins[pc++]];
            Obj *val = vm_stack[vm_sp - 1];
            Obj *e = env->env.parent;
            Obj *where = NULL;
            for (; e && e != R_Empty; e = e->env.parent) {
                if (e == R_Base ? sym->sym.value != NULL : env_get(e, sym) != NULL) { where = e; break; }
            }
            if (!where || where == R_Base) where = R_Global;
            val->named = 2;
            env_set(where, sym, val);
            R_Visible = 0;
            break;
        }
        case OP_RMVAR: env_remove(env, K[ins[pc++]]); break;
        case OP_POP: vm_sp--; break;
        case OP_POPN: vm_sp -= ins[pc++]; break;
        case OP_JMP: pc = ins[pc]; break;
        case OP_BRIFNOT: {
            int target = ins[pc++];
            Obj *call = K[ins[pc++]];
            Obj *x = vm_stack[--vm_sp];
            if (!truthy(x, call)) pc = target;
            break;
        }
        case OP_LAND1: case OP_LOR1: {
            int and = ins[pc - 1] == OP_LAND1;
            int target = ins[pc++];
            Obj *call = K[ins[pc++]];
            Obj *x = lgl_scalar(vm_stack[vm_sp - 1], call, and ? "&&" : "||");
            int l = as_lgl1(x);
            if (and && l == 0) { vm_stack[vm_sp - 1] = R_False; pc = target; }
            else if (!and && l == 1) { vm_stack[vm_sp - 1] = R_True; pc = target; }
            else vm_stack[vm_sp - 1] = l == NA_LGL ? mk_lgl(NA_LGL) : (l ? R_True : R_False);
            R_Visible = 1;
            break;
        }
        case OP_LAND2: case OP_LOR2: {
            int and = ins[pc - 1] == OP_LAND2;
            Obj *call = K[ins[pc++]];
            Obj *y = lgl_scalar(vm_stack[--vm_sp], call, and ? "&&" : "||");
            int l2 = as_lgl1(y);
            int l1 = as_lgl1(vm_stack[vm_sp - 1]);
            int r;
            if (and) r = l1 == 0 || l2 == 0 ? 0 : (l1 == NA_LGL || l2 == NA_LGL) ? NA_LGL : 1;
            else r = l1 == 1 || l2 == 1 ? 1 : (l1 == NA_LGL || l2 == NA_LGL) ? NA_LGL : 0;
            vm_stack[vm_sp - 1] = r == NA_LGL ? mk_lgl(NA_LGL) : r ? R_True : R_False;
            R_Visible = 1;
            break;
        }
        case OP_MKCLOS: push(mk_closure(K[ins[pc++]], env)); R_Visible = 1; break;
        case OP_DOTS: {
            Obj *dots = env_lookup(env, S_dots, NULL);
            if (!dots) rerror(R_Nil, "'...' used in an incorrect context");
            Obj *v = alloc_vec(T_DOTS, dots->type == T_DOTS ? LEN(dots) : 0);
            v->v.tags = calloc((size_t)(LEN(v) ? LEN(v) : 1), sizeof(Obj *));
            push(v);
            for (int64_t i = 0; i < LEN(v); i++) {
                Obj *p = OBJS(dots)[i];
                OBJS(v)[i] = p == R_Missing ? R_Missing : force(p);
                v->v.tags[i] = dots->v.tags ? dots->v.tags[i] : NULL;
            }
            break;
        }
        case OP_CALLB: {
            Obj *site = K[ins[pc++]];
            int n = ins[pc++];
            int flags = ins[pc++];
            Obj *call = OBJS(site)[0];
            Obj *fn = find_fun(OBJS(site)[1], env);
            int first = vm_sp - n;
            // flatten ... values
            int argc = 0, hasdots = 0;
            for (int i = 0; i < n; i++) {
                Obj *a = vm_stack[first + i];
                if (a->type == T_DOTS) { argc += (int)LEN(a); hasdots = 1; }
                else argc++;
            }
            Obj **argv, **names;
            Obj *argvobj = NULL, *nameobj = NULL;
            Obj *nbuf[16];
            if (!hasdots) {
                argv = &vm_stack[first];
                names = n <= 16 ? nbuf : xmalloc(sizeof(Obj *) * (size_t)n);
                for (int i = 0; i < n; i++) names[i] = call->v.tags ? call->v.tags[i + 1] : NULL;
            } else {
                argvobj = mk_list(argc);
                push(argvobj);
                nameobj = mk_list(argc);
                push(nameobj);
                argv = OBJS(argvobj);
                names = OBJS(nameobj);
                int k = 0;
                for (int i = 0; i < n; i++) {
                    Obj *a = vm_stack[first + i];
                    if (a->type == T_DOTS) {
                        for (int64_t j = 0; j < LEN(a); j++) {
                            argv[k] = OBJS(a)[j];
                            names[k++] = a->v.tags ? a->v.tags[j] : NULL;
                        }
                    } else {
                        argv[k] = a;
                        names[k++] = call->v.tags ? call->v.tags[i + 1] : NULL;
                    }
                }
                for (int i = 0; i < argc; i++) if (!names[i]) names[i] = NULL;
            }
            Obj *r;
            R_Visible = 1;
            if (fn->type == T_BUILTIN && (fn->bi.kind & 15) == BI_EAGER) {
                int sa = in_assign;
                in_assign = flags & CALLB_ASSIGN;
                r = apply_builtin_values(fn, call, argc, argv, names, env);
                in_assign = sa;
            } else if (fn->type == T_BUILTIN) {
                r = call_builtin(fn, call, argc, argv, names, env);
            } else {
                Obj *args = values_to_args(argc, argv, names);
                push(args);
                r = apply_closure(call, fn, args, env, NULL);
            }
            if (!hasdots && names != nbuf) free(names);
            vm_sp = first;
            push(r);
            break;
        }
        case OP_CALL: {
            Obj *site = K[ins[pc++]];
            Obj *fn = vm_stack[vm_sp - 1];
            Obj *call = OBJS(site)[0];
            Obj *r;
            R_Visible = 1;
            if (fn->type == T_CLOS) {
                Obj *args = promise_args(site, env);
                push(args);
                r = apply_closure(call, fn, args, env, NULL);
            } else if (fn->type == T_BUILTIN && (fn->bi.kind & 15) == BI_SPECIAL) {
                Obj *args = promise_args(site, env);
                push(args);
                r = call_builtin(fn, call, (int)LEN(args), OBJS(args), args->v.tags, env);
            } else if (fn->type == T_BUILTIN) {
                Obj *args = promise_args(site, env);
                push(args);
                for (int64_t i = 0; i < LEN(args); i++)
                    if (OBJS(args)[i] != R_Missing) OBJS(args)[i] = force(OBJS(args)[i]);
                r = apply_builtin_values(fn, call, (int)LEN(args), OBJS(args), args->v.tags, env);
            } else rerror(call, "attempt to apply non-function");
            vm_sp--; // args
            vm_stack[vm_sp - 1] = r;
            break;
        }
        case OP_RETURN: {
            Obj *r = vm_stack[--vm_sp];
            if (ins[pc - 1] == OP_RETURN && pc < code->code.n) {
                // an explicit return() not at the end of this code
                if (!is_body) {
                    Ctx *c = fun_ctx(env);
                    if (!c) rerror(R_Nil, "no function to return from, jumping to top level");
                    jump_to_ctx(c, r);
                }
            }
            vm_sp = base;
            unprotect(2);
            return r;
        }
        case OP_INVISIBLE: R_Visible = 0; break;
        case OP_VISIBLE: R_Visible = 1; break;
        case OP_FORPREP: {
            Obj *seq = vm_stack[vm_sp - 1];
            if (inherits(seq, "factor")) {
                Obj *lv = getattr(seq, S_levels);
                Obj *s = alloc_vec(T_STR, LEN(seq));
                for (int64_t i = 0; i < LEN(seq); i++) {
                    int k = INTS(seq)[i];
                    OBJS(s)[i] = k == NA_INT ? R_NaString : OBJS(lv)[k - 1];
                }
                vm_stack[vm_sp - 1] = s;
            } else if (seq->type != T_NULL && !is_vector_type(seq->type) && seq->type != T_DOTS)
                rerror(R_Nil, "invalid for() loop sequence");
            push(mk_int(0));
            break;
        }
        case OP_FORSTEP: {
            int target = ins[pc++];
            Obj *var = K[ins[pc++]];
            Obj *seq = vm_stack[vm_sp - 2];
            Obj *ctr = vm_stack[vm_sp - 1];
            int i = INTS(ctr)[0];
            if (i >= r_length(seq)) { pc = target; break; }
            INTS(ctr)[0] = i + 1;
            Obj *v;
            switch (seq->type) {
            case T_INT: v = mk_int(INTS(seq)[i]); break;
            case T_DBL: v = mk_dbl(DBLS(seq)[i]); break;
            case T_LGL: v = mk_lgl(LGLS(seq)[i]); break;
            case T_STR: v = mk_strobj(OBJS(seq)[i]); break;
            case T_LIST: v = OBJS(seq)[i]; v->named = 2; break;
            default: v = R_Nil;
            }
            env_set(env, var, v);
            if (v->named < 1) v->named = 1;
            break;
        }
        case OP_JMPSP: {
            int target = ins[pc++];
            int depth = ins[pc++];
            vm_sp = base + depth;
            pc = target;
            break;
        }
        case OP_PICK: push(vm_stack[base + ins[pc++]]); break;
        case OP_BREAKERR: rerror(R_Nil, "no loop for break/next, jumping to top level");
        default: rerror(R_Nil, "bad bytecode %d", ins[pc - 1]);
        }
    }
}

Obj *eval_code(Obj *code, Obj *env) { return vm_run(code, env, 0); }

Obj *eval(Obj *expr, Obj *env) {
    switch (expr->type) {
    case T_SYM:
        R_Visible = 1;
        if (expr == R_Missing) return R_Missing;
        return get_var(expr, env);
    case T_PROM: return force(expr);
    case T_LANG: {
        Obj *code = compile_expr(expr, NULL);
        protect(code);
        Obj *r = vm_run(code, env, 0);
        unprotect(1);
        return r;
    }
    default:
        R_Visible = 1;
        return expr;
    }
}

// --- S3: UseMethod and NextMethod ---
static Obj *dispatch_object(Ctx *c) {
    Obj *formals = c->fn->clo.formals;
    if (LEN(formals) == 0) return R_Nil;
    Obj *fnames = getattr(formals, S_names);
    const char *first = CS(OBJS(fnames)[0]);
    if (!strcmp(first, "...")) {
        Obj *d = env_get(c->env, S_dots);
        if (d && d->type == T_DOTS && LEN(d) > 0) return force(OBJS(d)[0]);
        return R_Nil;
    }
    Obj *v = env_get(c->env, mk_sym(first));
    if (!v) return R_Nil;
    if (v == R_Missing) return R_Nil;
    return force(v);
}

static Obj *class_desc(Obj *cls) {
    Buf b = {0};
    if (LEN(cls) == 1) buf_puts(&b, CS(OBJS(cls)[0]));
    else {
        buf_puts(&b, "c(");
        for (int64_t i = 0; i < LEN(cls); i++) buf_printf(&b, "%s'%s'", i ? ", " : "", CS(OBJS(cls)[i]));
        buf_puts(&b, ")");
    }
    Obj *r = mk_char(b.s);
    buf_free(&b);
    return r;
}

static Obj *bi_UseMethod(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    if (argc < 1) rerror(call, "'UseMethod' called with no arguments");
    Obj *g = force(argv[0]);
    if (g->type != T_STR || LEN(g) != 1) rerror(call, "'generic' argument must be a character string");
    const char *generic = CS(OBJS(g)[0]);
    Ctx *c = fun_ctx(env);
    if (!c) rerror(call, "UseMethod called from outside a function");
    Obj *obj = argc > 1 ? force(argv[1]) : dispatch_object(c);
    protect(obj);
    Obj *cls = implicit_class(obj);
    protect(cls);
    Obj *defenv = c->fn->clo.env;
    Obj *m = NULL;
    int64_t at = 0;
    for (int64_t i = 0; i < LEN(cls) && !m; i++) {
        m = lookup_method(generic, CS(OBJS(cls)[i]), c->callenv, defenv);
        at = i;
    }
    if (!m) {
        m = lookup_method(generic, "default", c->callenv, defenv);
        at = LEN(cls);
    }
    if (!m) {
        Obj *d = class_desc(cls);
        rerror(c->call, "no applicable method for '%s' applied to an object of class \"%s\"", generic, CS(d));
    }
    Obj *vars = dispatch_vars(generic, cls, at, c->callenv, defenv, m);
    protect(vars);
    Obj *r;
    if (m->type == T_BUILTIN) {
        Obj *args = c->promargs;
        int n = (int)LEN(args);
        for (int i = 0; i < n; i++) if (OBJS(args)[i] != R_Missing) OBJS(args)[i] = force(OBJS(args)[i]);
        R_NoDispatch = 1;
        r = apply_fn(m, c->call, n, OBJS(args), args->v.tags, c->callenv);
    } else {
        r = apply_closure(c->call, m, c->promargs, c->callenv, vars);
    }
    unprotect(3);
    jump_to_ctx(c, r);
}

static Obj *bi_NextMethod(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    Ctx *c = fun_ctx(env);
    if (!c) rerror(call, "NextMethod called from outside a method dispatch");
    Obj *gen = env_get(env, S_Generic);
    Obj *cls = env_get(env, S_Class);
    const char *generic = NULL;
    if (gen && gen->type == T_STR) generic = CS(OBJS(gen)[0]);
    else {
        // the function name: generic.class
        Obj *f = OBJS(c->call)[0];
        if (f->type == T_SYM) {
            static char buf[256];
            snprintf(buf, sizeof buf, "%s", f->sym.name);
            char *dot = strchr(buf, '.');
            if (dot) *dot = 0;
            generic = buf;
        }
        if (!generic) rerror(call, "generic function not specified");
    }
    if (!cls) {
        Obj *obj = dispatch_object(c);
        cls = implicit_class(obj);
        Obj *f = OBJS(c->call)[0];
        // drop classes up to the one matching this method's name
        int64_t at = 0;
        if (f->type == T_SYM) {
            const char *dot = strchr(f->sym.name, '.');
            for (int64_t i = 0; dot && i < LEN(cls); i++) if (!strcmp(CS(OBJS(cls)[i]), dot + 1)) { at = i; break; }
        }
        Obj *r = alloc_vec(T_STR, LEN(cls) - at);
        for (int64_t i = at; i < LEN(cls); i++) OBJS(r)[i - at] = OBJS(cls)[i];
        cls = r;
    }
    protect(cls);
    Obj *callenv = env_get(env, S_GenericCallEnv);
    if (!callenv) callenv = c->callenv;
    Obj *defenv = env_get(env, S_GenericDefEnv);
    Obj *m = NULL;
    int64_t at = 1;
    for (int64_t i = 1; i < LEN(cls) && !m; i++) {
        m = lookup_method(generic, CS(OBJS(cls)[i]), callenv, defenv);
        at = i;
    }
    if (!m) { m = lookup_method(generic, "default", callenv, defenv); at = LEN(cls); }
    int internal = 0;
    if (!m) {
        m = find_fun_opt(mk_sym(generic), R_Base);
        if (!m || m->type != T_BUILTIN) rerror(call, "no more methods for '%s'", generic);
        internal = 1;
    }
    // arguments: the formals' current values, then the rest of the call's
    Obj *args = shallow_dup(c->promargs);
    protect(args);
    // extra arguments given to NextMethod (after generic and object) are added
    for (int i = 2; i < argc; i++) {
        int64_t n = LEN(args);
        vec_reserve(args, n + 1);
        if (!args->v.tags) args->v.tags = calloc((size_t)args->v.cap, sizeof(Obj *));
        args->v.len = n + 1;
        OBJS(args)[n] = argv[i];
        args->v.tags[n] = names ? names[i] : NULL;
    }
    // the dispatched object is the first formal's current value
    Obj *formals = c->fn->clo.formals;
    if (LEN(formals) > 0 && LEN(args) > 0) {
        Obj *fnames = getattr(formals, S_names);
        const char *first = CS(OBJS(fnames)[0]);
        if (strcmp(first, "...")) {
            Obj *v = env_get(c->env, mk_sym(first));
            if (v && v != R_Missing) {
                int64_t k = 0;
                if (args->v.tags) for (int64_t i = 0; i < LEN(args); i++)
                    if (args->v.tags[i] && !strcmp(args->v.tags[i]->sym.name, first)) { k = i; break; }
                OBJS(args)[k] = v;
            }
        }
    }
    Obj *r;
    if (m->type == T_BUILTIN || internal) {
        int n = (int)LEN(args);
        for (int i = 0; i < n; i++) if (OBJS(args)[i] != R_Missing) OBJS(args)[i] = force(OBJS(args)[i]);
        R_NoDispatch = 1;
        r = apply_fn(m, c->call, n, OBJS(args), args->v.tags, callenv);
        R_NoDispatch = 0;
    } else {
        Obj *vars = dispatch_vars(generic, cls, at, callenv, defenv, m);
        protect(vars);
        r = apply_closure(c->call, m, args, callenv, vars);
        unprotect(1);
    }
    unprotect(2);
    return r;
}

static Obj *bi_standardGeneric(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    rerror(call, "S4 classes are not supported");
}

void vm_init(void) {
    vm_stack = xmalloc(sizeof(Obj *) * VM_STACK_SIZE);
    vm_cap = VM_STACK_SIZE;
    def_builtin("UseMethod", bi_UseMethod, BI_SPECIAL);
    def_builtin("NextMethod", bi_NextMethod, BI_EAGER);
    def_builtin("standardGeneric", bi_standardGeneric, BI_EAGER);
}

Obj *mk_closure_pub(Obj *fnexpr, Obj *env);
Obj *mk_closure_pub(Obj *fnexpr, Obj *env) { return mk_closure(fnexpr, env); }
