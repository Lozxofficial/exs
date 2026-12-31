// lisp_eval.h: the evaluator, lambda lists, non-local exits, dynamic
// bindings, conditions and restarts.

// ---------- frames for non-local exits ----------
enum { FR_BLOCK, FR_TAGBODY, FR_CATCH, FR_UNWIND, FR_HANDLER, FR_RESTART, FR_TOP };

typedef struct Frame {
    jmp_buf jb;
    struct Frame *prev;
    int kind;
    V tag;          // T_TAG (block, tagbody, handler-case, restart-case) or catch tag
    size_t sdepth;  // special binding stack depth to restore
    V handlers;     // handler list to restore
    V restarts;     // restart list to restore
} Frame;

static Frame *top_frame;
static Frame *pending_target;  // where the current non-local exit goes
static V pending_go;           // tagbody: the body position to resume at
static V pending_cond;         // handler-case: the condition
static int pending_clause;     // handler-case / restart-case: the clause
static V pending_args;         // restart-case: the restart's arguments

static V handler_list = NULL;  // list of #(type fn tag clause), innermost first
static V restart_list = NULL;  // list of restart objects (instances of RESTART)

// special binding stack
typedef struct { V sym, old; } SBind;
static SBind *sstack;
static size_t sdepth, scap;

static void bind_special(V sym, V val) {
    if (sdepth == scap) {
        scap = scap ? scap * 2 : 256;
        sstack = realloc(sstack, scap * sizeof(SBind));
    }
    sstack[sdepth].sym = sym;
    sstack[sdepth++].old = SYM(sym)->value;
    SYM(sym)->value = val;
}
static void unbind_to(size_t d) {
    while (sdepth > d) {
        sdepth--;
        SYM(sstack[sdepth].sym)->value = sstack[sdepth].old;
    }
}

static inline void push_frame(Frame *f, int kind) {
    f->kind = kind;
    f->prev = top_frame;
    f->sdepth = sdepth;
    f->handlers = handler_list;
    f->restarts = restart_list;
    f->tag = NIL;
    top_frame = f;
}
static inline void pop_frame(Frame *f) { top_frame = f->prev; }

static char *stack_limit;
static bool stack_overflowing;

// Called after longjmp lands on f: undo what happened inside it.
static void land(Frame *f) {
    unbind_to(f->sdepth);
    handler_list = f->handlers;
    restart_list = f->restarts;
    top_frame = f->prev;
    stack_overflowing = false;
}

static _Noreturn void unwind_to(Frame *target) {
    pending_target = target;
    for (Frame *f = top_frame; f && f != target; f = f->prev)
        if (f->kind == FR_UNWIND) longjmp(f->jb, 1);
    longjmp(target->jb, 1);
}

static V make_tag(void *frame, V name) {
    V t = alloc(T_TAG);
    t->u.tag.frame = frame;
    t->u.tag.name = name;
    return t;
}

// Markers that make venv entries special: (BLOCK_MARK . tag),
// (TAGBODY_MARK tag . body), (SYMMAC_MARK sym . expansion), (sym . SPECIAL_MARK).
static Obj block_mark_o, tagbody_mark_o, symmac_mark_o, special_mark_o;
#define BLOCK_MARK (&block_mark_o)
#define TAGBODY_MARK (&tagbody_mark_o)
#define SYMMAC_MARK (&symmac_mark_o)
#define SPECIAL_MARK (&special_mark_o)

static V DYN_NEXT;
static V S_STDOUT, S_STDIN, S_STDERR; // *%next-methods*: the method chain of the running method

static void mark_extra_roots(void) {
    mark_symtab();
    for (size_t i = 0; i < sdepth; i++) { mpush(sstack[i].sym); mpush(sstack[i].old); }
    mpush(handler_list);
    mpush(restart_list);
    mpush(pending_go);
    mpush(pending_cond);
    mpush(pending_args);
    for (int i = 0; i < MV_MAX; i++) mpush(mv[i]);
}

// ---------- errors ----------
static int count_directives(const char *fmt) {
    int n = 0;
    for (const char *p = fmt; *p; p++)
        if (*p == '~') {
            p++;
            while (*p == ':' || *p == '@') p++;
            if (*p == 'A' || *p == 'S' || *p == 'a' || *p == 's' || *p == 'D' || *p == 'd') n++;
            if (!*p) break;
        }
    return n;
}

static _Noreturn void lerror(const char *fmt, ...) {
    int n = count_directives(fmt);
    V args[16];
    va_list ap;
    va_start(ap, fmt);
    for (int i = 0; i < n && i < 16; i++) args[i] = va_arg(ap, V);
    va_end(ap);
    V l = NIL;
    for (int i = n - 1; i >= 0; i--) l = cons(args[i], l);
    V c = make_condition("SIMPLE-ERROR", list(4, intern_kw("FORMAT-CONTROL"), mkstr(fmt), intern_kw("FORMAT-ARGUMENTS"), l));
    signal_error(c);
}

static V read_from_cstring(const char *s);

static _Noreturn void type_error(V datum, const char *expected) {
    V c = make_condition("TYPE-ERROR",
                         list(4, intern_kw("DATUM"), datum, intern_kw("EXPECTED-TYPE"), read_from_cstring(expected)));
    signal_error(c);
}

static _Noreturn void program_error(const char *fmt, V a) {
    V c = make_condition("PROGRAM-ERROR",
                         list(4, intern_kw("FORMAT-CONTROL"), mkstr(fmt), intern_kw("FORMAT-ARGUMENTS"), list(1, a)));
    signal_error(c);
}

// Runs the handlers that apply to cond. Returns if none of them took a
// non-local exit.
static void signal_condition(V cond) {
    V saved = handler_list;
    for (V h = handler_list; h != NIL; h = CDR(h)) {
        V rec = CAR(h);
        V *r = rec->u.vec.items;
        if (!typep(cond, r[0])) continue;
        if (r[1] == NIL) {
            // handler-case: exit to its frame
            Frame *f = r[2]->u.tag.frame;
            if (!f) continue;
            pending_cond = cond;
            pending_clause = (int)FIX(r[3]);
            unwind_to(f);
        }
        // handler-bind: run with the handlers outside this one in effect
        handler_list = CDR(h);
        funcall1(r[1], cond);
        handler_list = saved;
    }
}

static void invoke_debugger(V cond);

static _Noreturn void signal_error(V cond) {
    signal_condition(cond);
    invoke_debugger(cond);
    abort();
}

static void check_stack(void) {
    volatile char here;
    if ((char *)&here < stack_limit && !stack_overflowing) {
        stack_overflowing = true; // gives the handlers some room
        signal_error(make_condition("STORAGE-CONDITION",
                                    list(4, intern_kw("FORMAT-CONTROL"), mkstr("Control stack exhausted (deep recursion?)"),
                                         intern_kw("FORMAT-ARGUMENTS"), NIL)));
    }
    if ((char *)&here < stack_limit - 192 * 1024) {
        fputs("lisp: control stack exhausted\n", stderr);
        exit(70);
    }
}

// ---------- special forms ----------
enum {
    SF_NONE, SF_QUOTE, SF_IF, SF_PROGN, SF_LET, SF_LETSTAR, SF_SETQ, SF_FUNCTION, SF_LAMBDA,
    SF_FLET, SF_LABELS, SF_MACROLET, SF_SYMBOL_MACROLET, SF_BLOCK, SF_RETURN_FROM, SF_TAGBODY,
    SF_GO, SF_CATCH, SF_THROW, SF_UNWIND_PROTECT, SF_MVCALL, SF_MVPROG1, SF_THE, SF_LOCALLY,
    SF_EVAL_WHEN, SF_LOAD_TIME_VALUE, SF_PROGV, SF_HANDLER_CASE, SF_HANDLER_BIND,
    SF_RESTART_CASE, SF_DEFUN, SF_DEFMACRO, SF_MVBIND, SF_DBIND, SF_AND, SF_OR, SF_COND,
    SF_WHEN, SF_UNLESS, SF_RETURN, SF_PSETQ, SF_DECLARE,
};

static void def_sf(const char *name, int sf) { SYM(intern(name))->sf = sf; }

static V progn(V body, V venv, V fenv) {
    if (body == NIL) { mv_n = 1; return NIL; }
    while (CDR(body) != NIL) {
        eval(CAR(body), venv, fenv);
        body = CDR(body);
        if (!CONSP(body)) program_error("dotted list in body: ~S", body);
    }
    return eval(CAR(body), venv, fenv);
}

static inline bool is_declare(V x) { return CONSP(x) && CAR(x) == DECLARE; }

// Skips a docstring and declarations at the start of a body.
static V skip_decls(V body, bool doc) {
    for (;;) {
        if (!CONSP(body)) return body;
        V x = CAR(body);
        if (is_declare(x)) { body = CDR(body); continue; }
        if (doc && STRINGP(x) && CDR(body) != NIL) { body = CDR(body); doc = false; continue; }
        return body;
    }
}

// Variables declared special by the declarations at the start of body.
static bool declared_special(V body, V sym) {
    for (; CONSP(body); body = CDR(body)) {
        V x = CAR(body);
        if (STRINGP(x)) continue;
        if (!is_declare(x)) break;
        for (V d = CDR(x); CONSP(d); d = CDR(d))
            if (CONSP(CAR(d)) && CAR(CAR(d)) == SPECIAL)
                for (V s = CDR(CAR(d)); CONSP(s); s = CDR(s))
                    if (CAR(s) == sym) return true;
    }
    return false;
}

static inline V bind_var(V sym, V val, V venv, bool special) {
    if (special || (SYM(sym)->flags & SYM_SPECIAL)) {
        if (SYM(sym)->flags & SYM_CONSTANT) program_error("cannot bind the constant ~S", sym);
        bind_special(sym, val);
        return (SYM(sym)->flags & SYM_SPECIAL) ? venv : cons(cons(sym, SPECIAL_MARK), venv);
    }
    return cons(cons(sym, val), venv);
}

static V lookup_binding(V sym, V venv) {
    for (V e = venv; e != NIL; e = CDR(e)) {
        V b = CAR(e);
        if (CAR(b) == sym) return b;
        if (CAR(b) == SYMMAC_MARK && CAR(CDR(b)) == sym) return b;
    }
    return NULL;
}

static V sym_value(V sym) {
    V v = SYM(sym)->value;
    if (v == UNBOUND)
        signal_error(make_condition("UNBOUND-VARIABLE", list(2, intern_kw("NAME"), sym)));
    return v;
}

static V lookup_fn(V name, V fenv) {
    for (V e = fenv; e != NIL; e = CDR(e))
        if (CAR(CAR(e)) == name) return CDR(CAR(e));
    return NULL;
}

static V bind_ll(V ll, int n, V *argv, V venv, V fenv, bool destruct, V whole, V tail, V body);

static V destructure(V ll, V lst, V venv, V fenv, V body) {
    V whole = lst;
    int n = 0;
    V p = lst;
    for (; CONSP(p); p = CDR(p)) n++;
    V argv[n ? n : 1];
    int i = 0;
    for (p = lst; CONSP(p); p = CDR(p)) argv[i++] = CAR(p);
    return bind_ll(ll, n, argv, venv, fenv, true, whole, p, body);
}

static V list_from(int n, V *a, V tail) {
    V l = tail;
    for (int i = n - 1; i >= 0; i--) l = cons(a[i], l);
    return l;
}

static V kw_for(V var) {
    return intern_n(SYM(var)->name->u.str.s, SYM(var)->name->u.str.len, true);
}

// Binds the lambda list ll to the arguments. Returns the new venv.
// destruct: macro lambda list (nested patterns, &whole, dotted rest).
static V bind_ll(V ll, int n, V *argv, V venv, V fenv, bool destruct, V whole, V tail, V body) {
    int i = 0;
    enum { REQ, OPT, REST, KEY, AUX } state = REQ;
    bool has_rest = false, has_key = false, allow = false;
    bool check_special = CONSP(body) && (is_declare(CAR(body)) || (STRINGP(CAR(body)) && CONSP(CDR(body)) && is_declare(CAR(CDR(body)))));
#define SPECIALP(s) (check_special && declared_special(body, s))
    if (destruct && CONSP(ll) && CAR(ll) == K_WHOLE) {
        venv = bind_var(CAR(CDR(ll)), whole, venv, SPECIALP(CAR(CDR(ll))));
        ll = CDR(CDR(ll));
    }
    for (; ll != NIL; ll = CDR(ll)) {
        if (!CONSP(ll)) {
            // dotted: (a b . rest)
            venv = bind_var(ll, list_from(n - i, argv + i, tail), venv, SPECIALP(ll));
            i = n;
            has_rest = true;
            break;
        }
        V p = CAR(ll);
        if (p == K_OPTIONAL) { state = OPT; continue; }
        if (p == K_REST || p == K_BODY) { state = REST; continue; }
        if (p == K_KEY) { state = KEY; has_key = true; continue; }
        if (p == K_ALLOW) { allow = true; continue; }
        if (p == K_AUX) { state = AUX; continue; }
        if (p == K_ENVIRONMENT) {
            ll = CDR(ll);
            venv = bind_var(CAR(ll), NIL, venv, false);
            continue;
        }
        switch (state) {
        case REQ:
            if (i >= n) {
                if (destruct) lerror("too few elements to destructure ~S against ~S", whole, p);
                program_error("too few arguments (missing ~S)", p);
            }
            if (CONSP(p)) {
                if (!destruct) program_error("bad lambda list element ~S", p);
                venv = destructure(p, argv[i++], venv, fenv, NIL);
            } else venv = bind_var(p, argv[i++], venv, SPECIALP(p));
            break;
        case OPT: {
            V var = p, init = NIL, svar = NIL;
            if (CONSP(p)) { var = CAR(p); init = CADR(p); svar = CADDR(p); }
            V val;
            bool supplied = i < n;
            if (supplied) val = argv[i++];
            else val = eval(init, venv, fenv);
            if (CONSP(var)) venv = destructure(var, val, venv, fenv, NIL);
            else venv = bind_var(var, val, venv, SPECIALP(var));
            if (svar != NIL) venv = bind_var(svar, BOOL(supplied), venv, SPECIALP(svar));
            break;
        }
        case REST:
            if (CONSP(p) && destruct) venv = destructure(p, list_from(n - i, argv + i, tail), venv, fenv, NIL);
            else venv = bind_var(p, list_from(n - i, argv + i, tail), venv, SPECIALP(p));
            has_rest = true;
            break;
        case KEY: {
            V var = p, init = NIL, svar = NIL, key;
            if (CONSP(p)) { var = CAR(p); init = CADR(p); svar = CADDR(p); }
            if (CONSP(var)) { key = CAR(var); var = CADR(var); }
            else key = kw_for(var);
            if ((n - i) & 1) program_error("odd number of keyword arguments: ~S", list_from(n - i, argv + i, NIL));
            V val = UNBOUND;
            for (int k = i; k + 1 < n; k += 2)
                if (argv[k] == key) { val = argv[k + 1]; break; }
            bool supplied = val != UNBOUND;
            if (!supplied) val = eval(init, venv, fenv);
            if (CONSP(var)) venv = destructure(var, val, venv, fenv, NIL);
            else venv = bind_var(var, val, venv, SPECIALP(var));
            if (svar != NIL) venv = bind_var(svar, BOOL(supplied), venv, SPECIALP(svar));
            break;
        }
        case AUX: {
            V var = p, init = NIL;
            if (CONSP(p)) { var = CAR(p); init = CADR(p); }
            venv = bind_var(var, eval(init, venv, fenv), venv, SPECIALP(var));
            break;
        }
        }
    }
    if (has_key) {
        if ((n - i) & 1) program_error("odd number of keyword arguments: ~S", list_from(n - i, argv + i, NIL));
        (void)allow;
    } else if (i < n && !has_rest) {
        if (destruct) lerror("too many elements to destructure: ~S", whole);
        program_error("too many arguments: ~S", list_from(n, argv, NIL));
    } else if (!has_rest && tail != NIL && tail != NULL && destruct) {
        lerror("dotted list ~S does not match the lambda list", whole);
    }
#undef SPECIALP
    return venv;
}

static bool key_known(V ll, V key) {
    bool in_key = false;
    for (; CONSP(ll); ll = CDR(ll)) {
        V p = CAR(ll);
        if (p == K_KEY) { in_key = true; continue; }
        if (p == K_AUX) break;
        if (!in_key || p == K_ALLOW) continue;
        V var = CONSP(p) ? CAR(p) : p;
        V k = CONSP(var) ? CAR(var) : kw_for(var);
        if (k == key) return true;
    }
    return false;
}

static void check_keys(V ll, int n, V *argv) {
    // finds where the keyword arguments start: after required and optional
    int nfixed = 0;
    bool opt = false;
    for (V l = ll; CONSP(l); l = CDR(l)) {
        V p = CAR(l);
        if (p == K_OPTIONAL) { opt = true; continue; }
        if (p == K_REST || p == K_BODY) { l = CDR(l); continue; }
        if (p == K_KEY) break;
        if (p == K_ALLOW || p == K_AUX) break;
        (void)opt;
        nfixed++;
    }
    if (nfixed > n) return;
    for (int k = nfixed; k + 1 < n; k += 2)
        if (argv[k] == KW_ALLOW && argv[k + 1] != NIL) return;
    for (int k = nfixed; k + 1 < n; k += 2)
        if (argv[k] != KW_ALLOW && !key_known(ll, argv[k]))
            program_error("unknown keyword argument ~S", argv[k]);
}

static bool ll_needs_key_check(V ll) {
    bool key = false;
    for (; CONSP(ll); ll = CDR(ll)) {
        if (CAR(ll) == K_KEY) key = true;
        if (CAR(ll) == K_ALLOW) return false;
    }
    return key;
}

static V apply_closure(V fn, int n, V *argv) {
    V code = fn->u.fn.code;
    V ll = CAR(code), body = CDR(code);
    V env = fn->u.fn.env;
    V venv = env == NIL ? NIL : CAR(env), fenv = env == NIL ? NIL : CDR(env);
    size_t sd = sdepth;
    if (ll_needs_key_check(ll)) check_keys(ll, n, argv);
    venv = bind_ll(ll, n, argv, venv, fenv, false, NIL, NIL, body);
    V r = progn(skip_decls(body, true), venv, fenv);
    if (sdepth != sd) unbind_to(sd);
    return r;
}

static V apply(V fn, int n, V *argv) {
again:
    if (IS_PTR(fn)) switch (fn->type) {
        case T_BUILTIN: {
            if (n < fn->u.bi.min || (fn->u.bi.max >= 0 && n > fn->u.bi.max))
                program_error(n < fn->u.bi.min ? "too few arguments to ~S" : "too many arguments to ~S", fn->u.bi.name);
            mv_n = 1;
            V r = fn->u.bi.f(n, argv);
            if (!(fn->flags & 1)) mv_n = 1;
            return r;
        }
        case T_CLOSURE: return apply_closure(fn, n, argv);
        case T_GENERIC: return call_gf(fn, n, argv);
        case T_SYMBOL:
            if (fn != NIL) { fn = symbol_function(fn); goto again; }
            break;
        }
    type_error(fn, "FUNCTION");
}

static V funcall1(V fn, V a) { V v[1] = {a}; return apply(fn, 1, v); }
static V funcall2(V fn, V a, V b) { V v[2] = {a, b}; return apply(fn, 2, v); }

// ---------- macros ----------
static V call_macro(V mac, V form, V fenv) {
    V f = mac->u.mac.fn;
    if (f->type == T_BUILTIN) return funcall2(f, form, NIL);
    // a closure whose lambda list destructures the form's arguments
    V code = f->u.fn.code;
    V env = f->u.fn.env;
    V venv = env == NIL ? NIL : CAR(env), fe = env == NIL ? NIL : CDR(env);
    size_t sd = sdepth;
    V ll = CAR(code), body = CDR(code);
    V args = CDR(form);
    // &whole gets the whole form
    if (CONSP(ll) && CAR(ll) == K_WHOLE) {
        venv = bind_var(CADR(ll), form, venv, false);
        ll = CDDR(ll);
    }
    venv = destructure(ll, args, venv, fe, body);
    V r = progn(skip_decls(body, true), venv, fe);
    if (sdepth != sd) unbind_to(sd);
    mv_n = 1;
    (void)fenv;
    return r;
}

static V macro_of(V sym, V fenv) {
    if (!SYMBOLP(sym)) return NULL;
    V local = lookup_fn(sym, fenv);
    if (local) return (IS_PTR(local) && local->type == T_MACRO) ? local : NULL;
    V f = SYM(sym)->fn;
    if (f != UNBOUND && IS_PTR(f) && f->type == T_MACRO) return f;
    return NULL;
}

static V macroexpand_1(V form, V fenv, bool *expanded) {
    *expanded = false;
    if (!CONSP(form)) return form;
    V m = macro_of(CAR(form), fenv);
    if (!m) return form;
    *expanded = true;
    return call_macro(m, form, fenv);
}

static V make_macro(V fn) {
    V m = alloc(T_MACRO);
    m->u.mac.fn = fn;
    return m;
}

// The function named by name: a symbol or (setf sym).
static V function_named(V name, V fenv) {
    if (SYMBOLP(name)) {
        V f = lookup_fn(name, fenv);
        if (f) {
            if (f->type == T_MACRO) program_error("~S names a local macro, not a function", name);
            return f;
        }
        return symbol_function(name);
    }
    if (CONSP(name) && CAR(name) == SETF && CONSP(CDR(name))) {
        V s = CADR(name);
        V f = lookup_fn(name, fenv);
        if (f) return f;
        V g = SYM(s)->setf;
        if (g == NIL || g->type == T_MACRO)
            signal_error(make_condition("UNDEFINED-FUNCTION", list(2, intern_kw("NAME"), name)));
        return g;
    }
    type_error(name, "(OR SYMBOL (CONS (EQL SETF)))");
}

static V make_lambda(V lam, V venv, V fenv, V name) {
    // lam is (lambda ll . body)
    V rest = CDR(lam);
    if (!CONSP(rest)) program_error("bad lambda expression ~S", lam);
    return make_closure(rest, venv, fenv, name);
}

// Does the symbol occur anywhere in the tree?
static bool tree_has(V tree, V sym, int depth) {
    if (depth > 200) return true;
    while (CONSP(tree)) {
        if (tree_has(CAR(tree), sym, depth + 1)) return true;
        tree = CDR(tree);
    }
    return tree == sym;
}

static V eval_body_in_block(V name, V body, V venv, V fenv);

// ---------- eval ----------
static __attribute__((noinline)) V sf_tagbody(V x, V args, V venv, V fenv, Symbol *s) {
    (void)x; (void)s;
                Frame fr;
                push_frame(&fr, FR_TAGBODY);
                V tag = make_tag(&fr, NIL);
                fr.tag = tag;
                V nenv = cons(cons(TAGBODY_MARK, cons(tag, args)), venv);
                volatile V pc = args;
                if (setjmp(fr.jb)) {
                    land(&fr);
                    top_frame = &fr; // still inside
                    pc = pending_go;
                }
                while (pc != NIL) {
                    V form = CAR(pc);
                    pc = CDR(pc);
                    if (CONSP(form)) eval(form, nenv, fenv);
                }
                pop_frame(&fr);
                tag->u.tag.frame = NULL;
                mv_n = 1;
                return NIL;
            }

static __attribute__((noinline)) V sf_catch(V x, V args, V venv, V fenv, Symbol *s) {
    (void)x; (void)s;
                V t = eval(CAR(args), venv, fenv);
                Frame fr;
                push_frame(&fr, FR_CATCH);
                fr.tag = t;
                if (setjmp(fr.jb)) {
                    land(&fr);
                    return mv_n ? mv[0] : NIL;
                }
                V r = progn(CDR(args), venv, fenv);
                pop_frame(&fr);
                return r;
            }

static __attribute__((noinline)) V sf_unwind_protect(V x, V args, V venv, V fenv, Symbol *s) {
    (void)x; (void)s;
                Frame fr;
                push_frame(&fr, FR_UNWIND);
                if (setjmp(fr.jb)) {
                    land(&fr);
                    Frame *target = pending_target;
                    V go = pending_go, pc = pending_cond, pa = pending_args;
                    int cl = pending_clause;
                    int n = mv_n;
                    V saved[MV_MAX];
                    memcpy(saved, mv, sizeof saved);
                    progn(CDR(args), venv, fenv);
                    memcpy(mv, saved, sizeof saved);
                    mv_n = n;
                    pending_go = go; pending_cond = pc; pending_args = pa; pending_clause = cl;
                    unwind_to(target);
                }
                V r = eval(CAR(args), venv, fenv);
                pop_frame(&fr);
                int n = mv_n;
                V saved[MV_MAX];
                if (n == 1) saved[0] = r;
                else memcpy(saved, mv, sizeof saved);
                progn(CDR(args), venv, fenv);
                if (n == 1) { mv_n = 1; return saved[0]; }
                memcpy(mv, saved, sizeof saved);
                mv_n = n;
                return n ? mv[0] : NIL;
            }

static __attribute__((noinline)) V sf_mvcall(V x, V args, V venv, V fenv, Symbol *s) {
    (void)x; (void)s;
                V f = eval(CAR(args), venv, fenv);
                V all = NIL;
                int n = 0;
                for (V a = CDR(args); a != NIL; a = CDR(a)) {
                    V r = eval(CAR(a), venv, fenv);
                    if (mv_n == 1) { all = cons(r, all); n++; }
                    else for (int i = 0; i < mv_n; i++) { all = cons(mv[i], all); n++; }
                }
                V argv[n ? n : 1];
                for (int i = n - 1; i >= 0; i--) { argv[i] = CAR(all); all = CDR(all); }
                return apply(f, n, argv);
            }

static __attribute__((noinline)) V sf_mvprog1(V x, V args, V venv, V fenv, Symbol *s) {
    (void)x; (void)s;
                V r = eval(CAR(args), venv, fenv);
                int n = mv_n;
                V saved[MV_MAX];
                if (n == 1) saved[0] = r;
                else memcpy(saved, mv, sizeof saved);
                for (V a = CDR(args); a != NIL; a = CDR(a)) eval(CAR(a), venv, fenv);
                if (n == 1) { mv_n = 1; return saved[0]; }
                memcpy(mv, saved, sizeof saved);
                mv_n = n;
                return n ? mv[0] : NIL;
            }

static __attribute__((noinline)) V sf_mvbind(V x, V args, V venv, V fenv, Symbol *s) {
    (void)x; (void)s;
                // (multiple-value-bind (vars) form body)
                V vars = CAR(args);
                V r = eval(CADR(args), venv, fenv);
                int n = mv_n;
                if (n == 1) mv[0] = r;
                V body = CDDR(args);
                bool check = CONSP(body) && is_declare(CAR(body));
                size_t sd = sdepth;
                V nenv = venv;
                int i = 0;
                V vals[MV_MAX];
                memcpy(vals, mv, sizeof vals);
                for (V v = vars; v != NIL; v = CDR(v), i++)
                    nenv = bind_var(CAR(v), i < n ? vals[i] : NIL, nenv, check && declared_special(body, CAR(v)));
                V res = progn(skip_decls(body, false), nenv, fenv);
                if (sdepth != sd) unbind_to(sd);
                return res;
            }

static __attribute__((noinline)) V sf_dbind(V x, V args, V venv, V fenv, Symbol *s) {
    (void)x; (void)s;
                V ll = CAR(args);
                V val = eval(CADR(args), venv, fenv);
                V body = CDDR(args);
                size_t sd = sdepth;
                V nenv = destructure(ll, val, venv, fenv, body);
                V res = progn(skip_decls(body, false), nenv, fenv);
                if (sdepth != sd) unbind_to(sd);
                return res;
            }

static __attribute__((noinline)) V sf_progv(V x, V args, V venv, V fenv, Symbol *s) {
    (void)x; (void)s;
                V syms = eval(CAR(args), venv, fenv);
                V vals = eval(CADR(args), venv, fenv);
                size_t sd = sdepth;
                for (; syms != NIL; syms = cdr(syms)) {
                    bind_special(car(syms), vals == NIL ? UNBOUND : car(vals));
                    vals = cdr(vals);
                }
                V r = progn(CDDR(args), venv, fenv);
                unbind_to(sd);
                return r;
            }

static __attribute__((noinline)) V sf_defun(V x, V args, V venv, V fenv, Symbol *s) {
    (void)x; (void)s;
                V name = CAR(args), ll = CADR(args), body = CDDR(args);
                V bname = SYMBOLP(name) ? name : CADR(name);
                V b = body;
                // keep the docstring and declarations outside the block
                V pre = NIL;
                while (CONSP(b) && (is_declare(CAR(b)) || (STRINGP(CAR(b)) && CDR(b) != NIL))) {
                    pre = cons(CAR(b), pre);
                    b = CDR(b);
                }
                if (tree_has(b, intern("RETURN-FROM"), 0)) b = list(1, cons(BLOCK, cons(bname, b)));
                b = list_from(0, NULL, b);
                for (; pre != NIL; pre = CDR(pre)) b = cons(CAR(pre), b);
                V f = make_closure(cons(ll, b), venv, fenv, name);
                if (SYMBOLP(name)) {
                    if (SYM(name)->sf) program_error("cannot redefine the special operator ~S", name);
                    SYM(name)->fn = f;
                } else SYM(CADR(name))->setf = f;
                mv_n = 1;
                return name;
            }

static __attribute__((noinline)) V sf_defmacro(V x, V args, V venv, V fenv, Symbol *s) {
    (void)x; (void)s;
                V name = CAR(args), ll = CADR(args), body = CDDR(args);
                V code = cons(ll, list(1, cons(BLOCK, cons(name, skip_decls(body, true)))));
                SYM(name)->fn = make_macro(make_closure(code, venv, fenv, name));
                mv_n = 1;
                return name;
            }

static __attribute__((noinline)) V sf_handler_case(V x, V args, V venv, V fenv, Symbol *s) {
    (void)x; (void)s;
                // (handler-case form (type ([var]) body...)...)
                V form = CAR(args), clauses = CDR(args);
                V noerr = NULL;
                Frame fr;
                push_frame(&fr, FR_HANDLER);
                V tag = make_tag(&fr, NIL);
                fr.tag = tag;
                V hs = handler_list;
                V recs = NIL;
                int idx = 0;
                for (V c = clauses; c != NIL; c = CDR(c), idx++) {
                    V cl = CAR(c);
                    if (CAR(cl) == intern_kw("NO-ERROR")) { noerr = cl; continue; }
                    V rec = make_vector(4, NIL);
                    rec->u.vec.items[0] = CAR(cl);
                    rec->u.vec.items[1] = NIL;
                    rec->u.vec.items[2] = tag;
                    rec->u.vec.items[3] = MKFIX(idx);
                    recs = cons(rec, recs);
                }
                // the first clause is tried first: push in reverse
                for (V r = recs; r != NIL; r = CDR(r)) hs = cons(CAR(r), hs);
                if (setjmp(fr.jb)) {
                    land(&fr);
                    tag->u.tag.frame = NULL;
                    V cond = pending_cond;
                    for (int i = 0; i < pending_clause; i++) clauses = CDR(clauses);
                    V cl = CAR(clauses);
                    V vars = CADR(cl);
                    V nenv = venv;
                    if (vars != NIL) nenv = bind_var(CAR(vars), cond, venv, false);
                    size_t sd = sdepth;
                    V r = progn(skip_decls(CDDR(cl), false), nenv, fenv);
                    if (sdepth != sd) unbind_to(sd);
                    return r;
                }
                handler_list = hs;
                V r = eval(form, venv, fenv);
                handler_list = fr.handlers;
                pop_frame(&fr);
                tag->u.tag.frame = NULL;
                if (noerr) {
                    int n = mv_n;
                    V vals[MV_MAX];
                    if (n == 1) vals[0] = r;
                    else memcpy(vals, mv, sizeof vals);
                    V vl = list_from(n, vals, NIL);
                    size_t sd = sdepth;
                    V nenv = destructure(CADR(noerr), vl, venv, fenv, NIL);
                    V res = progn(CDDR(noerr), nenv, fenv);
                    if (sdepth != sd) unbind_to(sd);
                    return res;
                }
                return r;
            }

static __attribute__((noinline)) V sf_handler_bind(V x, V args, V venv, V fenv, Symbol *s) {
    (void)x; (void)s;
                V saved = handler_list;
                V recs = NIL;
                for (V b = CAR(args); b != NIL; b = CDR(b)) {
                    V rec = make_vector(4, NIL);
                    rec->u.vec.items[0] = CAR(CAR(b));
                    rec->u.vec.items[1] = eval(CADR(CAR(b)), venv, fenv);
                    recs = cons(rec, recs);
                }
                V hs = saved;
                for (V r = recs; r != NIL; r = CDR(r)) hs = cons(CAR(r), hs);
                handler_list = hs;
                V r = progn(CDR(args), venv, fenv);
                handler_list = saved;
                return r;
            }

static __attribute__((noinline)) V sf_restart_case(V x, V args, V venv, V fenv, Symbol *s) {
    (void)x; (void)s;
                // (restart-case form (name lambda-list [:report r] [:interactive i] [:test t] body...)...)
                Frame fr;
                push_frame(&fr, FR_RESTART);
                V tag = make_tag(&fr, NIL);
                fr.tag = tag;
                V rs = restart_list;
                V made = NIL;
                int idx = 0;
                for (V c = CDR(args); c != NIL; c = CDR(c), idx++) {
                    V cl = CAR(c);
                    V report = NIL;
                    V body = CDDR(cl);
                    while (CONSP(body) && SYMBOLP(CAR(body)) && (SYM(CAR(body))->flags & SYM_KEYWORD) && CONSP(CDR(body))) {
                        if (CAR(body) == intern_kw("REPORT")) report = CADR(body);
                        body = CDDR(body);
                    }
                    V r = make_condition("RESTART", list(8, intern_kw("NAME"), CAR(cl), intern_kw("TAG"), tag,
                                                         intern_kw("INDEX"), MKFIX(idx), intern_kw("REPORT"), report));
                    made = cons(r, made);
                }
                for (V m = made; m != NIL; m = CDR(m)) rs = cons(CAR(m), rs);
                if (setjmp(fr.jb)) {
                    land(&fr);
                    tag->u.tag.frame = NULL;
                    V c = CDR(args);
                    for (int i = 0; i < pending_clause; i++) c = CDR(c);
                    V cl = CAR(c);
                    V body = CDDR(cl);
                    while (CONSP(body) && SYMBOLP(CAR(body)) && (SYM(CAR(body))->flags & SYM_KEYWORD) && CONSP(CDR(body)))
                        body = CDDR(body);
                    size_t sd = sdepth;
                    V nenv = destructure(CADR(cl), pending_args, venv, fenv, NIL);
                    V r = progn(body, nenv, fenv);
                    if (sdepth != sd) unbind_to(sd);
                    return r;
                }
                restart_list = rs;
                V r = eval(CAR(args), venv, fenv);
                restart_list = fr.restarts;
                pop_frame(&fr);
                tag->u.tag.frame = NULL;
                return r;
            }

static __attribute__((noinline)) V sf_flet(V x, V args, V venv, V fenv, Symbol *s) {
    (void)x; (void)s;
                V nfenv = fenv;
                if (s->sf == SF_LABELS) {
                    // the functions see each other: make the env first
                    V cells = NIL;
                    for (V d = CAR(args); d != NIL; d = CDR(d)) {
                        V cell = cons(CAR(CAR(d)), NIL);
                        nfenv = cons(cell, nfenv);
                        cells = cons(cell, cells);
                    }
                    cells = nreverse_list(cells);
                    for (V d = CAR(args); d != NIL; d = CDR(d), cells = CDR(cells)) {
                        V def = CAR(d);
                        V name = CAR(def);
                        V body = CDDR(def);
                        V code = cons(CADR(def), list(1, cons(BLOCK, cons(SYMBOLP(name) ? name : CADR(name), body))));
                        CDR(CAR(cells)) = make_closure(code, venv, nfenv, name);
                    }
                } else {
                    for (V d = CAR(args); d != NIL; d = CDR(d)) {
                        V def = CAR(d);
                        V name = CAR(def);
                        V body = CDDR(def);
                        V f;
                        if (s->sf == SF_FLET) {
                            V code = cons(CADR(def), list(1, cons(BLOCK, cons(SYMBOLP(name) ? name : CADR(name), body))));
                            f = make_closure(code, venv, fenv, name);
                        } else {
                            V code = cons(CADR(def), list(1, cons(BLOCK, cons(name, body))));
                            f = make_macro(make_closure(code, NIL, fenv, name));
                        }
                        nfenv = cons(cons(name, f), nfenv);
                    }
                }
                V body = CDR(args);
                size_t sd = sdepth;
                V nenv = venv;
                // (declare (special ...)) in the body
                body = skip_decls(body, false);
                V r = progn(body, nenv, nfenv);
                if (sdepth != sd) unbind_to(sd);
                return r;
            }

static __attribute__((noinline)) V sf_symbol_macrolet(V x, V args, V venv, V fenv, Symbol *s) {
    (void)x; (void)s;
                V nenv = venv;
                for (V d = CAR(args); d != NIL; d = CDR(d))
                    nenv = cons(cons(SYMMAC_MARK, cons(CAR(CAR(d)), CADR(CAR(d)))), nenv);
                return progn(skip_decls(CDR(args), false), nenv, fenv);
            }

static __attribute__((noinline)) V sf_eval_when(V x, V args, V venv, V fenv, Symbol *s) {
    (void)x; (void)s;
                bool exec = false;
                for (V w = CAR(args); w != NIL; w = CDR(w)) {
                    const char *n = sym_name(CAR(w));
                    if (!strcmp(n, "EXECUTE") || !strcmp(n, "LOAD-TOPLEVEL")) exec = true;
                }
                if (!exec) { mv_n = 1; return NIL; }
                return progn(CDR(args), venv, fenv);
            }

static __attribute__((noinline)) V sf_return_from(V x, V args, V venv, V fenv, Symbol *s) {
    (void)x; (void)s;
                V name = s->sf == SF_RETURN ? NIL : CAR(args);
                V vform = s->sf == SF_RETURN ? CAR(args) : CADR(args);
                V tag = NULL;
                for (V e = venv; e != NIL; e = CDR(e)) {
                    V b = CAR(e);
                    if (CAR(b) == BLOCK_MARK && CDR(b)->u.tag.name == name) { tag = CDR(b); break; }
                }
                if (!tag) program_error("RETURN-FROM: no block named ~S is visible", name);
                V rv = eval(vform, venv, fenv);
                if (mv_n == 1) mv[0] = rv;
                Frame *f = tag->u.tag.frame;
                if (!f) signal_error(make_condition("CONTROL-ERROR", list(4, intern_kw("FORMAT-CONTROL"), mkstr("the block ~S has already been exited"), intern_kw("FORMAT-ARGUMENTS"), list(1, name))));
                unwind_to(f);
            }

static __attribute__((noinline)) V sf_go(V x, V args, V venv, V fenv, Symbol *s) {
    (void)x; (void)s;
                V label = CAR(args);
                for (V e = venv; e != NIL; e = CDR(e)) {
                    V b = CAR(e);
                    if (CAR(b) != TAGBODY_MARK) continue;
                    for (V p = CDR(CDR(b)); p != NIL; p = CDR(p))
                        if (!CONSP(CAR(p)) && eql(CAR(p), label)) {
                            Frame *f = CAR(CDR(b))->u.tag.frame;
                            if (!f) program_error("GO: the tagbody of ~S has been exited", label);
                            pending_go = CDR(p);
                            unwind_to(f);
                        }
                }
                program_error("GO: no tag named ~S is visible", label);
            }

static __attribute__((noinline)) V sf_throw(V x, V args, V venv, V fenv, Symbol *s) {
    (void)x; (void)s;
                V t = eval(CAR(args), venv, fenv);
                Frame *f = top_frame;
                for (; f; f = f->prev)
                    if (f->kind == FR_CATCH && f->tag == t) break;
                if (!f) signal_error(make_condition("CONTROL-ERROR", list(4, intern_kw("FORMAT-CONTROL"), mkstr("THROW: no catch tag ~S"), intern_kw("FORMAT-ARGUMENTS"), list(1, t))));
                V r = eval(CADR(args), venv, fenv);
                if (mv_n == 1) mv[0] = r;
                unwind_to(f);
            }

static int eval_depth;

static V eval(V x, V venv, V fenv) {
again:
    if (!IS_PTR(x)) { mv_n = 1; return x; }
    if (x->type == T_SYMBOL) {
        mv_n = 1;
        Symbol *s = x->u.sym;
        if (s->flags & SYM_CONSTANT) return s->value;
        if (venv != NIL) {
            V b = lookup_binding(x, venv);
            if (b) {
                if (CAR(b) == SYMMAC_MARK) { x = CDR(CDR(b)); goto again; }
                if (CDR(b) != SPECIAL_MARK) return CDR(b);
            }
        }
        V v = s->value;
        if (v == UNBOUND) return sym_value(x);
        return v;
    }
    if (x->type != T_CONS) { mv_n = 1; return x; }

    gc_safepoint();
    check_stack();
    V op = CAR(x), args = CDR(x);
    V fn;
    if (SYMBOLP(op)) {
        Symbol *s = op->u.sym;
        if (s->sf) switch (s->sf) {
            case SF_QUOTE: mv_n = 1; return CAR(args);
            case SF_IF: {
                V test = eval(CAR(args), venv, fenv);
                V rest = CDR(args);
                if (test != NIL) { x = CAR(rest); goto again; }
                rest = CDR(rest);
                if (rest == NIL) { mv_n = 1; return NIL; }
                x = CAR(rest);
                goto again;
            }
            case SF_PROGN:
                if (args == NIL) { mv_n = 1; return NIL; }
                while (CDR(args) != NIL) { eval(CAR(args), venv, fenv); args = CDR(args); }
                x = CAR(args);
                goto again;
            case SF_AND:
                if (args == NIL) { mv_n = 1; return T; }
                while (CDR(args) != NIL) {
                    if (eval(CAR(args), venv, fenv) == NIL) { mv_n = 1; return NIL; }
                    args = CDR(args);
                }
                x = CAR(args);
                goto again;
            case SF_OR:
                if (args == NIL) { mv_n = 1; return NIL; }
                while (CDR(args) != NIL) {
                    V v = eval(CAR(args), venv, fenv);
                    if (v != NIL) { mv_n = 1; return v; }
                    args = CDR(args);
                }
                x = CAR(args);
                goto again;
            case SF_WHEN:
            case SF_UNLESS: {
                V t = eval(CAR(args), venv, fenv);
                if ((t != NIL) == (s->sf == SF_WHEN)) return progn(CDR(args), venv, fenv);
                mv_n = 1;
                return NIL;
            }
            case SF_COND:
                for (; args != NIL; args = CDR(args)) {
                    V clause = CAR(args);
                    V t = eval(CAR(clause), venv, fenv);
                    if (t != NIL) {
                        if (CDR(clause) == NIL) { mv_n = 1; return t; }
                        return progn(CDR(clause), venv, fenv);
                    }
                }
                mv_n = 1;
                return NIL;
            case SF_LET:
            case SF_LETSTAR: {
                V bindings = CAR(args), body = CDR(args);
                size_t sd = sdepth;
                V nenv = venv;
                bool check = CONSP(body) && is_declare(CAR(body));
                if (s->sf == SF_LET) {
                    int n = 0;
                    for (V b = bindings; b != NIL; b = CDR(b)) n++;
                    V vals[n ? n : 1];
                    int i = 0;
                    for (V b = bindings; b != NIL; b = CDR(b), i++) {
                        V bnd = CAR(b);
                        vals[i] = CONSP(bnd) ? eval(CADR(bnd), venv, fenv) : NIL;
                    }
                    i = 0;
                    for (V b = bindings; b != NIL; b = CDR(b), i++) {
                        V bnd = CAR(b), var = CONSP(bnd) ? CAR(bnd) : bnd;
                        nenv = bind_var(var, vals[i], nenv, check && declared_special(body, var));
                    }
                } else {
                    for (V b = bindings; b != NIL; b = CDR(b)) {
                        V bnd = CAR(b), var = CONSP(bnd) ? CAR(bnd) : bnd;
                        V val = CONSP(bnd) ? eval(CADR(bnd), nenv, fenv) : NIL;
                        nenv = bind_var(var, val, nenv, check && declared_special(body, var));
                    }
                }
                body = skip_decls(body, false);
                if (sdepth == sd) {
                    // no dynamic bindings: evaluate the last form in place
                    if (body == NIL) { mv_n = 1; return NIL; }
                    while (CDR(body) != NIL) { eval(CAR(body), nenv, fenv); body = CDR(body); }
                    venv = nenv;
                    x = CAR(body);
                    goto again;
                }
                V r = progn(body, nenv, fenv);
                unbind_to(sd);
                return r;
            }
            case SF_SETQ:
            case SF_PSETQ: {
                V r = NIL;
                if (s->sf == SF_PSETQ) {
                    int n = 0;
                    for (V a = args; a != NIL; a = CDDR(a)) n++;
                    V vals[n ? n : 1];
                    int i = 0;
                    for (V a = args; a != NIL; a = CDDR(a)) vals[i++] = eval(CADR(a), venv, fenv);
                    i = 0;
                    for (V a = args; a != NIL; a = CDDR(a)) {
                        V q = list(2, QUOTE, vals[i++]);
                        eval(list(3, intern("SETQ"), CAR(a), q), venv, fenv);
                    }
                    mv_n = 1;
                    return NIL;
                }
                while (args != NIL) {
                    V var = CAR(args);
                    if (!CONSP(CDR(args))) program_error("odd number of arguments to SETQ: ~S", x);
                    if (!SYMBOLP(var)) program_error("cannot SETQ ~S", var);
                    V b = venv != NIL ? lookup_binding(var, venv) : NULL;
                    if (b && CAR(b) == SYMMAC_MARK) {
                        r = eval(list(3, SETF, CDR(CDR(b)), CADR(args)), venv, fenv);
                    } else {
                        r = eval(CADR(args), venv, fenv);
                        if (b && CDR(b) != SPECIAL_MARK) CDR(b) = r;
                        else {
                            if (SYM(var)->flags & SYM_CONSTANT) program_error("cannot set the constant ~S", var);
                            SYM(var)->value = r;
                        }
                    }
                    args = CDDR(args);
                }
                mv_n = 1;
                return r;
            }
            case SF_FUNCTION: {
                V f = CAR(args);
                mv_n = 1;
                if (CONSP(f) && CAR(f) == LAMBDA) return make_lambda(f, venv, fenv, NIL);
                return function_named(f, fenv);
            }
            case SF_LAMBDA: mv_n = 1; return make_lambda(x, venv, fenv, NIL);
            case SF_FLET:
            case SF_LABELS:
            case SF_MACROLET: return sf_flet(x, args, venv, fenv, s);

            case SF_SYMBOL_MACROLET: return sf_symbol_macrolet(x, args, venv, fenv, s);

            case SF_LOCALLY: return progn(skip_decls(args, false), venv, fenv);
            case SF_DECLARE: mv_n = 1; return NIL;
            case SF_THE: x = CADR(args); goto again;
            case SF_EVAL_WHEN: return sf_eval_when(x, args, venv, fenv, s);

            case SF_LOAD_TIME_VALUE: {
                V v = eval(CAR(args), NIL, NIL);
                CAR(x) = QUOTE;
                CDR(x) = cons(v, NIL);
                mv_n = 1;
                return v;
            }
            case SF_BLOCK: return eval_body_in_block(CAR(args), CDR(args), venv, fenv);
            case SF_RETURN:
            case SF_RETURN_FROM: return sf_return_from(x, args, venv, fenv, s);

            case SF_TAGBODY: return sf_tagbody(x, args, venv, fenv, s);

            case SF_GO: return sf_go(x, args, venv, fenv, s);

            case SF_CATCH: return sf_catch(x, args, venv, fenv, s);

            case SF_THROW: return sf_throw(x, args, venv, fenv, s);

            case SF_UNWIND_PROTECT: return sf_unwind_protect(x, args, venv, fenv, s);

            case SF_MVCALL: return sf_mvcall(x, args, venv, fenv, s);

            case SF_MVPROG1: return sf_mvprog1(x, args, venv, fenv, s);

            case SF_MVBIND: return sf_mvbind(x, args, venv, fenv, s);

            case SF_DBIND: return sf_dbind(x, args, venv, fenv, s);

            case SF_PROGV: return sf_progv(x, args, venv, fenv, s);

            case SF_DEFUN: return sf_defun(x, args, venv, fenv, s);

            case SF_DEFMACRO: return sf_defmacro(x, args, venv, fenv, s);

            case SF_HANDLER_CASE: return sf_handler_case(x, args, venv, fenv, s);

            case SF_HANDLER_BIND: return sf_handler_bind(x, args, venv, fenv, s);

            case SF_RESTART_CASE: return sf_restart_case(x, args, venv, fenv, s);

            }
        // a function or a macro
        V local = fenv != NIL ? lookup_fn(op, fenv) : NULL;
        if (local) {
            if (local->type == T_MACRO) { x = call_macro(local, x, fenv); goto again; }
            fn = local;
        } else {
            fn = s->fn;
            if (fn == UNBOUND) {
                if (getenv("LISP_DEBUG")) { prin(x, S_STDERR, true); fprintf(stderr, " fenv-len=%d\n", (int)length(fenv)); }
                signal_error(make_condition("UNDEFINED-FUNCTION", list(2, intern_kw("NAME"), op)));
            }
            if (fn->type == T_MACRO) {
                V exp = call_macro(fn, x, fenv);
                // displace: later evaluations skip the expansion
                if (CONSP(exp)) { CAR(x) = CAR(exp); CDR(x) = CDR(exp); }
                else { CAR(x) = PROGN; CDR(x) = cons(exp, NIL); }
                goto again;
            }
        }
    } else if (CONSP(op) && CAR(op) == LAMBDA) {
        fn = make_lambda(op, venv, fenv, NIL);
    } else {
        program_error("illegal function call: ~S", x);
    }
    int n = 0;
    for (V a = args; a != NIL; a = CDR(a)) {
        n++;
        if (!CONSP(a)) program_error("dotted argument list in ~S", x);
    }
    V argv[n ? n : 1];
    int i = 0;
    for (V a = args; a != NIL; a = CDR(a)) argv[i++] = eval(CAR(a), venv, fenv);
    return apply(fn, n, argv);
}

static V eval_body_in_block(V name, V body, V venv, V fenv) {
    Frame fr;
    push_frame(&fr, FR_BLOCK);
    V tag = make_tag(&fr, name);
    fr.tag = tag;
    V nenv = cons(cons(BLOCK_MARK, tag), venv);
    if (setjmp(fr.jb)) {
        land(&fr);
        tag->u.tag.frame = NULL;
        return mv_n ? mv[0] : NIL;
    }
    V r = progn(body, nenv, fenv);
    pop_frame(&fr);
    tag->u.tag.frame = NULL;
    return r;
}
