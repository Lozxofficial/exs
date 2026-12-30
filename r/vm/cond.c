// Conditions: errors, warnings, messages, handlers and restarts.
#include <stdlib.h>
#include <string.h>
#include "r.h"

Handler *handler_top;
Obj *pending_warnings;     // list of (message CHAR, call) pairs
int R_Interactive;
static int handler_ids;
int vm_depth_get(void);
void vm_depth_set(int d);

// restarts (muffleWarning, muffleMessage, abort): contexts to jump to
typedef struct Restart {
    struct Restart *prev;
    const char *name;
    Ctx *ctx;
} Restart;
static Restart *restart_top;

static Obj *current_cond;   // handed to an exiting handler
static Handler *current_handler;

void mark_extra_roots(void (*mark)(Obj *));
void mark_extra_roots(void (*mark)(Obj *)) {
    mark(pending_warnings);
    mark(current_cond);
    mark(cur_call);
}

static Obj *mk_class2(const char *a, const char *b, const char *c) {
    int n = 1 + (b != NULL) + (c != NULL);
    Obj *cls = alloc_vec(T_STR, n);
    int k = 0;
    OBJS(cls)[k++] = mk_char(a);
    if (b) OBJS(cls)[k++] = mk_char(b);
    if (c) OBJS(cls)[k++] = mk_char(c);
    return cls;
}

Obj *mk_cond(const char *msg, Obj *call, const char *cls1, const char *cls2) {
    Obj *c = mk_list(2);
    protect(c);
    OBJS(c)[0] = mk_str(msg);
    OBJS(c)[1] = call ? call : R_Nil;
    Obj *nm = alloc_vec(T_STR, 2);
    OBJS(nm)[0] = mk_char("message");
    OBJS(nm)[1] = mk_char("call");
    setattr(c, S_names, nm);
    setattr(c, S_class, mk_class2(cls1, cls2, "condition"));
    unprotect(1);
    return c;
}

static const char *cond_msg(Obj *cond) {
    Obj *m = list_get(cond, "message");
    if (m && m->type == T_STR && LEN(m) > 0) return CS(OBJS(m)[0]);
    return "";
}
static Obj *cond_call(Obj *cond) {
    Obj *c = list_get(cond, "call");
    return c ? c : R_Nil;
}

static int cond_has_class(Obj *cond, const char *cls) {
    Obj *c = get_class(cond);
    for (int64_t i = 0; c != R_Nil && i < LEN(c); i++)
        if (!strcmp(CS(OBJS(c)[i]), cls)) return 1;
    return 0;
}

static char *call_line1(Obj *call) {
    char *d = deparse_str(call);
    char *nl = strchr(d, '\n');
    if (nl) *nl = 0;
    return d;
}

static int line1_len(const char *s) {
    const char *nl = strchr(s, '\n');
    return nl ? (int)(nl - s) : (int)strlen(s);
}

static void format_error(Buf *b, Obj *call, const char *msg) {
    if (call && call != R_Nil) {
        char *dc = call_line1(call);
        if ((int)strlen(dc) + line1_len(msg) > 61) buf_printf(b, "Error in %s : \n  %s\n", dc, msg);
        else buf_printf(b, "Error in %s : %s\n", dc, msg);
        free(dc);
    } else buf_printf(b, "Error: %s\n", msg);
}

static void print_calls_line(void) {
    // "Calls: f -> g" for errors raised more than one function deep
    const char *names[64];
    int n = 0;
    Ctx *stack[256];
    int ns = 0;
    for (Ctx *c = ctx_top; c && ns < 256; c = c->prev) if (c->kind == CTX_FUN) stack[ns++] = c;
    for (int i = ns - 1; i >= 0 && n < 64; i--) {
        Obj *f = OBJS(stack[i]->call)[0];
        if (stack[i]->call->type == T_LANG && f->type == T_SYM) names[n++] = f->sym.name;
        else names[n++] = "<Anonymous>";
    }
    if (n < 2) return;
    Buf b = {0};
    buf_puts(&b, "Calls: ");
    for (int i = 0; i < n; i++) buf_printf(&b, "%s%s", i ? " -> " : "", names[i]);
    buf_puts(&b, "\n");
    out_err(b.s);
    buf_free(&b);
}

Ctx *top_ctx(void);

// an error nobody handled: print it and go back to the top level
_Noreturn static void error_to_top(Obj *cond, Obj *call) {
    Buf b = {0};
    format_error(&b, call, cond_msg(cond));
    out_flush();
    out_err(b.s);
    buf_free(&b);
    print_calls_line();
    Ctx *t = top_ctx();
    jump_to_ctx(t, cond);
}

// walk the handlers for a condition; exiting handlers jump, calling ones return
void signal_cond(Obj *cond, int is_message) {
    (void)is_message;
    protect(cond);
    Handler *h = handler_top;
    while (h) {
        if (cond_has_class(cond, CS(h->cls))) {
            if (h->target) {
                current_cond = cond;
                current_handler = h;
                jump_to_ctx(h->target, cond);
            }
            Handler *saved = handler_top;
            handler_top = h->prev;
            call_fn1(h->fn, cond);
            handler_top = saved;
        }
        h = h->prev;
    }
    unprotect(1);
}

_Noreturn void signal_error_cond(Obj *cond, Obj *call) {
    signal_cond(cond, 0);
    error_to_top(cond, call);
}

static Obj *find_caller_call(void) {
    return cur_call ? cur_call : R_Nil;
}

_Noreturn void rerror(Obj *call, const char *fmt, ...) {
    char msg[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (!call || call == R_Nil) call = find_caller_call();
    Obj *cond = mk_cond(msg, call, "simpleError", "error");
    signal_error_cond(cond, call);
}

_Noreturn void rerrorc(const char *fmt, ...) {
    char msg[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    rerror(cur_call, "%s", msg);
}

int opt_warn = 0;

static void add_pending_warning(const char *msg, Obj *call) {
    if (opt_warn < 0) return;
    if (opt_warn >= 1) {
        Buf b = {0};
        if (call && call != R_Nil) {
            char *dc = call_line1(call);
            if (6 + (int)strlen(dc) + line1_len(msg) > 75) buf_printf(&b, "Warning in %s :\n  %s\n", dc, msg);
            else buf_printf(&b, "Warning in %s : %s\n", dc, msg);
            free(dc);
        } else buf_printf(&b, "Warning: %s\n", msg);
        out_flush();
        out_err(b.s);
        buf_free(&b);
        return;
    }
    if (!pending_warnings) pending_warnings = mk_list(0);
    int64_t n = LEN(pending_warnings);
    if (n >= 100) return;
    vec_reserve(pending_warnings, n + 2);
    pending_warnings->v.len = n + 2;
    OBJS(pending_warnings)[n] = mk_char(msg);
    OBJS(pending_warnings)[n + 1] = call ? call : R_Nil;
}

static void warning_cond(Obj *cond);

void rwarning(Obj *call, const char *fmt, ...) {
    char msg[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    Obj *cond = mk_cond(msg, call ? call : R_Nil, "simpleWarning", "warning");
    warning_cond(cond);
}

void rwarningc(const char *fmt, ...) {
    char msg[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    rwarning(cur_call, "%s", msg);
}

static Obj *last_warnings;

void print_warnings(void) {
    if (!pending_warnings || LEN(pending_warnings) == 0) return;
    out_flush();
    int64_t n = LEN(pending_warnings) / 2;
    Buf b = {0};
    if (n == 1) {
        buf_puts(&b, "Warning message:\n");
        Obj *call = OBJS(pending_warnings)[1];
        const char *msg = CS(OBJS(pending_warnings)[0]);
        if (call != R_Nil) {
            char *dc = call_line1(call);
            if (6 + (int)strlen(dc) + line1_len(msg) > 75) buf_printf(&b, "In %s :\n  %s\n", dc, msg);
            else buf_printf(&b, "In %s : %s\n", dc, msg);
            free(dc);
        } else buf_printf(&b, "%s \n", msg);
    } else if (n <= 10) {
        buf_puts(&b, "Warning messages:\n");
        for (int64_t i = 0; i < n; i++) {
            Obj *call = OBJS(pending_warnings)[2 * i + 1];
            const char *msg = CS(OBJS(pending_warnings)[2 * i]);
            if (call != R_Nil) {
                char *dc = call_line1(call);
                if (10 + (int)strlen(dc) + line1_len(msg) > 75) buf_printf(&b, "%lld: In %s :\n  %s\n", (long long)i + 1, dc, msg);
                else buf_printf(&b, "%lld: In %s : %s\n", (long long)i + 1, dc, msg);
                free(dc);
            } else buf_printf(&b, "%lld: %s \n", (long long)i + 1, msg);
        }
    } else if (n < 50) {
        buf_printf(&b, "There were %lld warnings (use warnings() to see them)\n", (long long)n);
    } else {
        buf_puts(&b, "There were 50 or more warnings (use warnings() to see the first 50)\n");
    }
    out_err(b.s);
    buf_free(&b);
    last_warnings = pending_warnings;
    pending_warnings = NULL;
}

// --- contexts for the top level and catching ---
static Ctx *toplevel;
Ctx *top_ctx(void) { return toplevel; }

void set_top_ctx(Ctx *c);
void set_top_ctx(Ctx *c) { toplevel = c; }

// run fn(data) inside a catching context; returns 1 if it finished normally
static void push_restart(Restart *r, const char *name, Ctx *c) {
    r->name = name;
    r->ctx = c;
    r->prev = restart_top;
    restart_top = r;
}

static void warning_cond(Obj *cond) {
    protect(cond);
    Ctx c;
    memset(&c, 0, sizeof c);
    c.kind = CTX_CATCH;
    c.sp = vm_sp;
    c.ph = protect_height();
    c.prev = ctx_top;
    Restart r;
    Restart *saved_r = restart_top;
    Handler *saved_h = handler_top;
    int depth = vm_depth_get();
    ctx_top = &c;
    push_restart(&r, "muffleWarning", &c);
    if (setjmp(c.jb) == 0) {
        signal_cond(cond, 0);
        ctx_top = c.prev;
        restart_top = saved_r;
        add_pending_warning(cond_msg(cond), cond_call(cond));
    } else {
        ctx_top = c.prev;
        restart_top = saved_r;
        handler_top = saved_h;
        vm_depth_set(depth);
    }
    unprotect(1);
}

static void message_cond(Obj *cond) {
    protect(cond);
    Ctx c;
    memset(&c, 0, sizeof c);
    c.kind = CTX_CATCH;
    c.sp = vm_sp;
    c.ph = protect_height();
    c.prev = ctx_top;
    Restart r;
    Restart *saved_r = restart_top;
    Handler *saved_h = handler_top;
    int depth = vm_depth_get();
    ctx_top = &c;
    push_restart(&r, "muffleMessage", &c);
    if (setjmp(c.jb) == 0) {
        signal_cond(cond, 1);
        ctx_top = c.prev;
        restart_top = saved_r;
        out_flush();
        out_err(cond_msg(cond));
    } else {
        ctx_top = c.prev;
        restart_top = saved_r;
        handler_top = saved_h;
        vm_depth_set(depth);
    }
    unprotect(1);
}

// --- builtins ---
static Obj *dots_message(int argc, Obj **argv, Obj **names, int start) {
    Buf b = {0};
    buf_puts(&b, "");
    for (int i = start; i < argc; i++) {
        if (names && names[i]) continue;
        Obj *x = as_char_vec(argv[i]);
        for (int64_t k = 0; k < LEN(x); k++) buf_puts(&b, CS(OBJS(x)[k]));
    }
    Obj *r = mk_char(b.s ? b.s : "");
    buf_free(&b);
    return r;
}

static int named_flag(int argc, Obj **argv, Obj **names, const char *name, int def) {
    for (int i = 0; i < argc; i++)
        if (names && names[i] && !strcmp(names[i]->sym.name, name)) return as_lgl1(argv[i]) == 1;
    return def;
}

static Obj *caller_call(Obj *env) {
    Ctx *c = fun_ctx(env);
    return c ? c->call : R_Nil;
}

static Obj *bi_stop(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    int callf = named_flag(argc, argv, names, "call.", 1);
    Obj *ccall = callf ? caller_call(env) : R_Nil;
    if (argc >= 1 && (!names || !names[0]) && argv[0]->type == T_LIST && cond_has_class(argv[0], "condition")) {
        Obj *cond = argv[0];
        signal_cond(cond, 0);
        error_to_top(cond, cond_call(cond));
    }
    Obj *msg = dots_message(argc, argv, names, 0);
    Obj *cond = mk_cond(CS(msg), ccall, "simpleError", "error");
    signal_error_cond(cond, ccall);
}

static Obj *bi_warning(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    int callf = named_flag(argc, argv, names, "call.", 1);
    Obj *ccall = callf ? caller_call(env) : R_Nil;
    if (argc >= 1 && argv[0]->type == T_LIST && cond_has_class(argv[0], "condition")) {
        warning_cond(argv[0]);
        R_Visible = 0;
        return mk_str(cond_msg(argv[0]));
    }
    Obj *msg = dots_message(argc, argv, names, 0);
    protect(msg);
    Obj *cond = mk_cond(CS(msg), ccall, "simpleWarning", "warning");
    warning_cond(cond);
    unprotect(1);
    R_Visible = 0;
    return mk_strobj(msg);
}

static Obj *bi_message(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    int appendLF = named_flag(argc, argv, names, "appendLF", 1);
    Obj *cond;
    if (argc >= 1 && argv[0]->type == T_LIST && cond_has_class(argv[0], "condition")) cond = argv[0];
    else {
        Obj *msg = dots_message(argc, argv, names, 0);
        protect(msg);
        Buf b = {0};
        buf_puts(&b, CS(msg));
        if (appendLF) buf_puts(&b, "\n");
        cond = mk_cond(b.s ? b.s : "", caller_call(env), "simpleMessage", "message");
        buf_free(&b);
        unprotect(1);
    }
    message_cond(cond);
    R_Visible = 0;
    return R_Nil;
}

static Obj *bi_signalCondition(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    if (argc < 1) rerror(call, "argument \"cond\" is missing");
    signal_cond(argv[0], 0);
    return R_Nil;
}

static Obj *bi_invokeRestart(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    if (argc < 1) rerror(call, "argument \"r\" is missing");
    const char *name = as_cstr1(argv[0]);
    for (Restart *r = restart_top; r; r = r->prev)
        if (!strcmp(r->name, name)) {
            restart_top = r->prev;
            jump_to_ctx(r->ctx, R_Nil);
        }
    if (!strcmp(name, "abort")) jump_to_ctx(top_ctx(), R_Nil);
    rerror(call, "no 'restart' '%s' found", name);
}

static Obj *bi_computeRestarts(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    int n = 0;
    for (Restart *r = restart_top; r; r = r->prev) n++;
    Obj *l = mk_list(n);
    int i = 0;
    for (Restart *r = restart_top; r; r = r->prev) OBJS(l)[i++] = mk_str(r->name);
    return l;
}

// tryCatch(expr, class = handler, ..., finally = expr)
static Obj *bi_tryCatch(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    Obj *expr = NULL, *finally = NULL;
    int nh = 0;
    Handler hs[32];
    Ctx c;
    memset(&c, 0, sizeof c);
    c.kind = CTX_CATCH;
    c.prev = ctx_top;
    Handler *saved_h = handler_top;
    Restart *saved_r = restart_top;
    // handlers are installed so the first one listed is tried first
    Obj *hfns[32];
    Obj *hcls[32];
    for (int i = 0; i < argc; i++) {
        const char *nm = names && names[i] ? names[i]->sym.name : NULL;
        if (!nm || !strcmp(nm, "expr")) { if (!expr) expr = argv[i]; continue; }
        if (!strcmp(nm, "finally")) { finally = argv[i]; continue; }
        if (nh >= 32) rerror(call, "too many handlers");
        Obj *f = force(argv[i]);
        if (!is_function(f)) rerror(call, "handler for '%s' is not a function", nm);
        hfns[nh] = f;
        hcls[nh] = mk_char(nm);
        protect(f);
        protect(hcls[nh]);
        nh++;
    }
    for (int i = nh - 1; i >= 0; i--) {
        hs[i].cls = hcls[i];
        hs[i].fn = hfns[i];
        hs[i].target = &c;
        hs[i].id = ++handler_ids;
        hs[i].prev = handler_top;
        handler_top = &hs[i];
    }
    c.sp = vm_sp;
    c.ph = protect_height();
    c.env = env;
    if (finally) { c.onexit = mk_list(1); OBJS(c.onexit)[0] = finally; }
    int depth = vm_depth_get();
    Obj *result = R_Nil;
    int vis = 1;
    ctx_top = &c;
    if (setjmp(c.jb) == 0) {
        result = expr ? force(expr) : R_Nil;
        vis = R_Visible;
        c.onexit = NULL;
        ctx_top = c.prev;
        handler_top = saved_h;
    } else {
        c.onexit = NULL;
        ctx_top = c.prev;
        handler_top = saved_h;
        restart_top = saved_r;
        vm_depth_set(depth);
        Handler *h = current_handler;
        Obj *cond = current_cond;
        current_cond = NULL;
        protect(cond);
        if (finally) {
            // run the handler with finally still pending
            Ctx f;
            memset(&f, 0, sizeof f);
            f.kind = CTX_CATCH;
            f.prev = ctx_top;
            f.sp = vm_sp;
            f.ph = protect_height();
            ctx_top = &f;
            if (setjmp(f.jb) == 0) {
                result = call_fn1(h->fn, cond);
                vis = R_Visible;
                ctx_top = f.prev;
            } else {
                // an error in the handler: run finally, then pass it on
                ctx_top = f.prev;
                Obj *pending = f.retval;
                protect(pending);
                force(finally);
                Ctx *t = ctx_top;
                while (t && t->kind != CTX_CATCH && t->kind != CTX_TOP) t = t->prev;
                (void)pending;
                jump_to_ctx(top_ctx(), pending);
            }
        } else {
            result = call_fn1(h->fn, cond);
            vis = R_Visible;
        }
        unprotect(1);
    }
    if (finally) {
        protect(result);
        force(finally);
        unprotect(1);
    }
    R_Visible = vis;
    return result;
}

static Obj *bi_withCallingHandlers(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    Obj *expr = NULL;
    Handler hs[32];
    int nh = 0;
    Handler *saved = handler_top;
    Obj *fns[32], *cls[32];
    for (int i = 0; i < argc; i++) {
        const char *nm = names && names[i] ? names[i]->sym.name : NULL;
        if (!nm || !strcmp(nm, "expr")) { if (!expr) expr = argv[i]; continue; }
        if (nh >= 32) break;
        fns[nh] = force(argv[i]);
        protect(fns[nh]);
        cls[nh] = mk_char(nm);
        protect(cls[nh]);
        nh++;
    }
    for (int i = nh - 1; i >= 0; i--) {
        hs[i].cls = cls[i];
        hs[i].fn = fns[i];
        hs[i].target = NULL;
        hs[i].prev = handler_top;
        handler_top = &hs[i];
    }
    Obj *r = expr ? force(expr) : R_Nil;
    handler_top = saved;
    unprotect(2 * nh);
    return r;
}

static Obj *muffler(Obj *call, int argc, Obj **argv, Obj **names, Obj *env, const char *cls, const char *restart) {
    Obj *expr = argc > 0 ? argv[0] : R_Nil;
    Handler h;
    h.cls = mk_char(cls);
    protect(h.cls);
    // a builtin handler that invokes the restart
    Obj *body = lang2(mk_sym("invokeRestart"), mk_str(restart));
    protect(body);
    Obj *fexpr = mk_lang(S_function, 3);
    protect(fexpr);
    Obj *formals = mk_list(1);
    OBJS(formals)[0] = R_Missing;
    setattr(formals, S_names, mk_str("c"));
    OBJS(fexpr)[1] = formals;
    OBJS(fexpr)[2] = body;
    OBJS(fexpr)[3] = R_Nil;
    Obj *fn = eval(fexpr, R_Base);
    h.fn = fn;
    protect(fn);
    h.target = NULL;
    h.prev = handler_top;
    Handler *saved = handler_top;
    handler_top = &h;
    Obj *r = force(expr);
    handler_top = saved;
    unprotect(4);
    return r;
}

static Obj *bi_suppressWarnings(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    return muffler(call, argc, argv, names, env, "warning", "muffleWarning");
}
static Obj *bi_suppressMessages(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    return muffler(call, argc, argv, names, env, "message", "muffleMessage");
}

// try(expr, silent = FALSE)
static Obj *bi_try(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    Obj *expr = NULL;
    int silent = 0;
    for (int i = 0; i < argc; i++) {
        const char *nm = names && names[i] ? names[i]->sym.name : NULL;
        if (nm && !strcmp(nm, "silent")) silent = as_lgl1(force(argv[i])) == 1;
        else if (!expr) expr = argv[i];
        else silent = as_lgl1(force(argv[i])) == 1;
    }
    Handler h;
    Ctx c;
    memset(&c, 0, sizeof c);
    c.kind = CTX_CATCH;
    c.prev = ctx_top;
    h.cls = mk_char("error");
    protect(h.cls);
    h.fn = R_Nil;
    h.target = &c;
    h.prev = handler_top;
    Handler *saved = handler_top;
    Restart *saved_r = restart_top;
    handler_top = &h;
    c.sp = vm_sp;
    c.ph = protect_height();
    int depth = vm_depth_get();
    ctx_top = &c;
    Obj *r;
    if (setjmp(c.jb) == 0) {
        r = expr ? force(expr) : R_Nil;
        ctx_top = c.prev;
        handler_top = saved;
    } else {
        ctx_top = c.prev;
        handler_top = saved;
        restart_top = saved_r;
        vm_depth_set(depth);
        Obj *cond = current_cond;
        protect(cond);
        Buf b = {0};
        Obj *ecall = cond_call(cond);
        Ctx *fc = fun_ctx(env);
        // stop() straight inside try(): R reports the try() call itself
        if (ecall == R_Nil || (fc && ecall == fc->call)) ecall = call;
        format_error(&b, ecall, cond_msg(cond));
        if (!silent) { out_flush(); out_err(b.s); }
        r = mk_str(b.s);
        buf_free(&b);
        protect(r);
        setattr(r, S_class, mk_str("try-error"));
        setattr(r, mk_sym("condition"), cond);
        unprotect(2);
        R_Visible = 0;
    }
    unprotect(1);
    return r;
}

static Obj *bi_simpleCond(Obj *call, int argc, Obj **argv, Obj **names, Obj *env, const char *c1, const char *c2) {
    const char *msg = argc > 0 ? as_cstr1(argv[0]) : "";
    Obj *ccall = argc > 1 ? argv[1] : R_Nil;
    return mk_cond(msg, ccall, c1, c2);
}
static Obj *bi_simpleError(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    return bi_simpleCond(call, argc, argv, names, env, "simpleError", "error");
}
static Obj *bi_simpleWarning(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    return bi_simpleCond(call, argc, argv, names, env, "simpleWarning", "warning");
}
static Obj *bi_simpleMessage(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    return bi_simpleCond(call, argc, argv, names, env, "simpleMessage", "message");
}
static Obj *bi_simpleCondition(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    const char *msg = argc > 0 ? as_cstr1(argv[0]) : "";
    Obj *ccall = argc > 1 ? argv[1] : R_Nil;
    Obj *c = mk_cond(msg, ccall, "simpleCondition", NULL);
    return c;
}

static Obj *bi_conditionMessage(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    if (argc < 1) rerror(call, "argument \"c\" is missing");
    Obj *m = list_get(argv[0], "message");
    return m ? m : R_Nil;
}
static Obj *bi_conditionCall(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    if (argc < 1) rerror(call, "argument \"c\" is missing");
    Obj *m = list_get(argv[0], "call");
    return m ? m : R_Nil;
}

static Obj *bi_warnings(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    if (!last_warnings) return R_Nil;
    int64_t n = LEN(last_warnings) / 2;
    Obj *l = mk_list(n);
    protect(l);
    Obj *nm = alloc_vec(T_STR, n);
    setattr(l, S_names, nm);
    for (int64_t i = 0; i < n; i++) {
        OBJS(l)[i] = OBJS(last_warnings)[2 * i + 1];
        OBJS(nm)[i] = OBJS(last_warnings)[2 * i];
    }
    unprotect(1);
    return l;
}

static Obj *bi_geterrmessage(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) { return mk_str(""); }

void cond_builtins_init(void) {
    def_builtin("stop", bi_stop, BI_EAGER);
    def_builtin("warning", bi_warning, BI_EAGER);
    def_builtin("message", bi_message, BI_EAGER);
    def_builtin("packageStartupMessage", bi_message, BI_EAGER);
    def_builtin("signalCondition", bi_signalCondition, BI_EAGER);
    def_builtin("invokeRestart", bi_invokeRestart, BI_EAGER);
    def_builtin("computeRestarts", bi_computeRestarts, BI_EAGER);
    def_builtin("tryCatch", bi_tryCatch, BI_SPECIAL);
    def_builtin("withCallingHandlers", bi_withCallingHandlers, BI_SPECIAL);
    def_builtin("suppressWarnings", bi_suppressWarnings, BI_SPECIAL);
    def_builtin("suppressMessages", bi_suppressMessages, BI_SPECIAL);
    def_builtin("suppressPackageStartupMessages", bi_suppressMessages, BI_SPECIAL);
    def_builtin("try", bi_try, BI_SPECIAL);
    def_builtin("simpleError", bi_simpleError, BI_EAGER);
    def_builtin("simpleWarning", bi_simpleWarning, BI_EAGER);
    def_builtin("simpleMessage", bi_simpleMessage, BI_EAGER);
    def_builtin("simpleCondition", bi_simpleCondition, BI_EAGER);
    def_builtin("conditionMessage", bi_conditionMessage, BI_EAGER);
    def_builtin("conditionCall", bi_conditionCall, BI_EAGER);
    def_builtin("warnings", bi_warnings, BI_EAGER);
    def_builtin("geterrmessage", bi_geterrmessage, BI_EAGER);
}

void cond_init(void) {}

// after an error reaches the top level
void cond_reset(void) {
    handler_top = NULL;
    restart_top = NULL;
}
int has_pending_warnings(void) { return pending_warnings && LEN(pending_warnings) > 0; }
