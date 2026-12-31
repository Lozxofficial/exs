// The virtual machine: runs bytecode on a value stack with a stack of frames.
//
// Calls from bytecode to bytecode (methods, blocks, procs) push a frame and
// continue in the same loop, so deep Ruby recursion doesn't use the C stack.
// C functions that call back into Ruby (sort with a block, say) run a nested
// loop. Exceptions, break, next and non-local return unwind through `unw`:
// a function that sees one in progress returns Qundef.
#include "node.h"
#include "ops.h"

#define MAX_FRAMES 12000
#define VSTACK_SIZE (1 << 18)

Unwind unw;
Frame *frames, *cf;
VALUE *vstack, *vsp;
static uint64_t id_counter = 1;
CRef *top_cref;
bool vm_dump;
char *c_stack_top;
VALUE errinfo = Qnil;

// C functions being run, for backtraces
typedef struct { Method *m; Frame *f; } CCall;
static CCall ccalls[4096];
static int nccalls;

uint64_t new_id(void) { return ++id_counter; }
int vm_depth(void) { return (int)(cf - frames); }

void vm_mark_roots(void) {
    for (VALUE *p = vstack; p < vsp; p++) gc_mark_value(*p);
    for (Frame *f = frames; f <= cf; f++) {
        gc_mark_value(f->self);
        gc_mark_value(f->env);
        gc_mark_value(f->block);
        gc_mark_value(f->proc);
        for (CRef *c = f->cref; c; c = c->next) gc_mark_value(c->klass);
        if (f->me) gc_mark_value(f->me->owner), gc_mark_value(f->me->proc);
    }
    gc_mark_value(unw.val);
    gc_mark_value(unw.ttag);
    gc_mark_value(errinfo);
    if (globals)
        for (long i = 0; i < globals->cap; i++)
            if (globals->keys[i] && globals->keys[i] != (uintptr_t)-1) gc_mark_value(globals->vals[i]);
}

void vm_init(void) {
    frames = xcalloc(MAX_FRAMES, sizeof(Frame));
    vstack = xcalloc(VSTACK_SIZE, sizeof(VALUE));
    vsp = vstack;
    cf = frames - 1;
}

// --- exceptions ---
VALUE exc_new_str(VALUE klass, VALUE msg) {
    VALUE e = rb_obj_alloc(klass);
    ivar_set(e, intern("@message"), msg);
    return e;
}

VALUE exc_new(VALUE klass, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    return exc_new_str(klass, str_cstr(buf));
}

static VALUE frame_label(Frame *f) {
    Iseq *is = f->iseq;
    const char *prefix = (f->flags & F_BLOCK) ? "block in " : "";
    Method *me = f->me;
    if (is->type == IS_TOP || (!me && (f->flags & F_BLOCK) && f->cref == top_cref))
        return str_fmt("%s<main>", prefix);
    if (is->type == IS_CLASS) {
        VALUE k = f->self;
        return str_fmt("<%s:%s>", (RBASIC(k)->flags & FL_MODULE) ? "module" : "class", id_name(is->name));
    }
    if (me) {
        VALUE owner = me->owner;
        if (RBASIC(owner)->flags & FL_SINGLETON) {
            VALUE att = CX(owner)->attached;
            if (CLASS_P(att)) return str_fmt("%s%s.%s", prefix, cname(att), id_name(me->name));
            return str_fmt("%s%s", prefix, id_name(me->name));
        }
        return str_fmt("%s%s#%s", prefix, cname(owner), id_name(me->name));
    }
    return str_fmt("%s%s", prefix, id_name(is->name));
}

static int frame_line(Frame *f) {
    long pc = f->pc - f->iseq->code;
    if (pc < 0 || pc >= f->iseq->len) pc = f->iseq->len - 1;
    return pc >= 0 ? f->iseq->lines[pc] : 0;
}

static const char *disp_file(const char *file) {
    size_t n = strlen(file);
    if (n >= 11 && !strcmp(file + n - 11, "/prelude.rb")) return "<internal:prelude>";
    return file;
}

VALUE current_backtrace(int skip) {
    VALUE bt = ary_new();
    int ci = nccalls - 1;
    for (Frame *f = cf; f >= frames; f--) {
        // C functions called from this frame come first
        while (ci >= 0 && ccalls[ci].f == f) {
            Method *m = ccalls[ci].m;
            if (m->owner == mKernel && (m->name == intern("raise") || m->name == intern("fail"))) {
                ci--;
                continue;
            }
            const char *own = cname(m->owner);
            if (RBASIC(m->owner)->flags & FL_SINGLETON) {
                VALUE att = CX(m->owner)->attached;
                if (CLASS_P(att))
                    ary_push(bt, str_fmt("%s:%d:in '%s.%s'", disp_file(f->iseq->file), frame_line(f), cname(att), id_name(m->name)));
                else ary_push(bt, str_fmt("%s:%d:in '%s'", disp_file(f->iseq->file), frame_line(f), id_name(m->name)));
            } else ary_push(bt, str_fmt("%s:%d:in '%s#%s'", disp_file(f->iseq->file), frame_line(f), own, id_name(m->name)));
            ci--;
        }
        if (skip > 0) {
            skip--;
            continue;
        }
        VALUE label = frame_label(f);
        ary_push(bt, str_fmt("%s:%d:in '%s'", disp_file(f->iseq->file), frame_line(f), str_cz(label)));
    }
    return bt;
}

VALUE raise_exc(VALUE exc) {
    if (!RTEST(ivar_get(exc, intern("@__backtrace")))) ivar_set(exc, intern("@__backtrace"), current_backtrace(0));
    unw.kind = U_RAISE;
    unw.val = exc;
    unw.tag = 0;
    return Qundef;
}

VALUE rb_raise(VALUE klass, const char *fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    return raise_exc(exc_new_str(klass, str_cstr(buf)));
}

VALUE arity_error(int argc, int min, int max) {
    if (max == min) return rb_raise(cArgumentError, "wrong number of arguments (given %d, expected %d)", argc, min);
    if (max < 0) return rb_raise(cArgumentError, "wrong number of arguments (given %d, expected %d+)", argc, min);
    return rb_raise(cArgumentError, "wrong number of arguments (given %d, expected %d..%d)", argc, min, max);
}

static const char *recv_desc(VALUE recv, char *buf, int n) {
    if (recv == Qnil) return "nil";
    if (recv == Qtrue) return "true";
    if (recv == Qfalse) return "false";
    if (recv == main_obj) return "main:Object";
    if (CLASS_P(recv)) {
        snprintf(buf, n, "%s %s", (RBASIC(recv)->flags & FL_MODULE) ? "module" : "class", cname(recv));
        return buf;
    }
    snprintf(buf, n, "an instance of %s", obj_cname(recv));
    return buf;
}

VALUE no_method_error(VALUE recv, ID mid, bool vcall, bool priv) {
    char buf[256];
    const char *d = recv_desc(recv, buf, sizeof buf);
    if (recv == main_obj) d = "main";
    VALUE e;
    if (vcall) e = exc_new(cNameError, "undefined local variable or method '%s' for %s", id_name(mid), d);
    else e = exc_new(cNoMethodError, "%s method '%s' for %s", priv ? "private" : "undefined", id_name(mid), d);
    ivar_set(e, intern("@name"), ID2SYM(mid));
    ivar_set(e, intern("@receiver"), recv);
    return raise_exc(e);
}

// --- environments and frames ---
static VALUE env_new(long n, VALUE parent) {
    VALUE e = obj_alloc(T_ENV, 0);
    REnv *r = RENV(e);
    r->parent = parent;
    r->n = n;
    r->slots = n <= ENV_INLINE ? r->inl : xmalloc(n * sizeof(VALUE));
    for (long i = 0; i < n; i++) r->slots[i] = Qnil;
    return e;
}

static Frame *push_frame(Iseq *is, VALUE self, VALUE env, VALUE block, Method *me, CRef *cref, int flags) {
    if (cf + 1 >= frames + MAX_FRAMES - 1) {
        rb_raise(cSystemStackError, "stack level too deep");
        return 0;
    }
    Frame *f = ++cf;
    f->iseq = is;
    f->pc = is->code;
    f->self = self;
    f->env = env;
    f->block = block;
    f->proc = Qnil;
    f->bp = vsp;
    f->me = me;
    f->cref = cref;
    f->id = ++id_counter;
    f->home = f->id;
    f->brk = 0;
    f->flags = flags;
    return f;
}

static bool all_sym_keys(VALUE h) {
    HTab *t = RHASH(h)->t;
    if (!t) return true;
    for (long i = 0; i < t->len; i++)
        if (t->e[i].k != Qundef && !SYMBOL_P(t->e[i].k)) return false;
    return true;
}

static bool bind_params(Iseq *is, VALUE env, int argc, VALUE *argv, VALUE blk, bool strict) {
    VALUE *slots = RENV(env)->slots;
    volatile VALUE keep = Qnil;
    if (!strict && is->auto_splat && argc == 1) {
        VALUE a = argv[0];
        if (!ARRAY_P(a) && HEAP_P(a) && !STRING_P(a) && respond_to(a, id_to_ary, true)) {
            a = funcallv(a, id_to_ary, 0, 0, Qnil);
            if (a == Qundef) return false;
        }
        if (ARRAY_P(a)) {
            keep = a;
            argc = RARY(a)->len;
            argv = RARY(a)->ptr;
        }
    }
    VALUE kw = Qnil;
    int npos = is->req + is->post;
    if (is->has_kw && argc > npos && HASH_P(argv[argc - 1]) && all_sym_keys(argv[argc - 1])) kw = argv[--argc];
    if (strict) {
        if (argc < npos || (is->rest < 0 && argc > npos + is->opt)) {
            arity_error(argc, npos, is->rest >= 0 ? -1 : npos + is->opt);
            return false;
        }
    }
    int nopt = argc - npos;
    if (nopt < 0) nopt = 0;
    if (nopt > is->opt) nopt = is->opt;
    int ai = 0;
    for (int k = 0; k < is->req; k++) slots[is->pos[k]] = ai < argc ? argv[ai++] : Qnil;
    for (int k = 0; k < is->opt; k++) slots[is->pos[is->req + k]] = k < nopt ? argv[ai++] : Qundef;
    if (is->rest >= 0) {
        int nrest = argc - ai - is->post;
        if (nrest < 0) nrest = 0;
        VALUE r = ary_from(nrest, argv + ai);
        slots = RENV(env)->slots;
        slots[is->rest] = r;
        ai += nrest;
    }
    for (int k = 0; k < is->post; k++) slots[is->pos[is->req + is->opt + k]] = ai < argc ? argv[ai++] : Qnil;
    if (is->has_kw) {
        long used = 0;
        for (int k = 0; k < is->nkw; k++) {
            VALUE v;
            if (kw != Qnil && hash_lookup(kw, ID2SYM(is->kwn[k]), &v)) {
                slots[is->kwidx[k]] = v;
                used++;
            } else if (is->kwreq[k]) {
                rb_raise(cArgumentError, "missing keyword: :%s", id_name(is->kwn[k]));
                return false;
            } else slots[is->kwidx[k]] = Qundef;
        }
        if (is->kwrest >= 0) {
            VALUE rest = hash_new();
            slots[is->kwrest] = rest;
            if (kw != Qnil) {
                HTab *t = RHASH(kw)->t;
                for (long i = 0; t && i < t->len; i++) {
                    if (t->e[i].k == Qundef) continue;
                    bool known = false;
                    for (int k = 0; k < is->nkw; k++) known |= ID2SYM(is->kwn[k]) == t->e[i].k;
                    if (!known) hash_aset(rest, t->e[i].k, t->e[i].v);
                }
            }
        } else if (strict && kw != Qnil && used < (RHASH(kw)->t ? RHASH(kw)->t->count : 0)) {
            HTab *t = RHASH(kw)->t;
            for (long i = 0; i < t->len; i++) {
                if (t->e[i].k == Qundef) continue;
                bool known = false;
                for (int k = 0; k < is->nkw; k++) known |= ID2SYM(is->kwn[k]) == t->e[i].k;
                if (!known) {
                    rb_raise(cArgumentError, "unknown keyword: :%s", id_name(SYM2ID(t->e[i].k)));
                    return false;
                }
            }
        }
    }
    if (is->block >= 0) slots[is->block] = blk;
    (void)keep;
    return true;
}

// --- procs ---
static VALUE make_block(Frame *f, Iseq *is) {
    VALUE p = obj_alloc(T_PROC, cProc);
    RProc *r = RPROC(p);
    r->iseq = is;
    r->env = f->env;
    r->self = f->self;
    r->blk = f->block;
    r->cref = f->cref;
    r->me = f->me;
    r->home = f->home;
    r->brk = new_id();
    return p;
}

VALUE caller_block(void) { return cf >= frames ? cf->block : Qnil; }

VALUE sym_to_proc(VALUE sym) {
    VALUE p = obj_alloc(T_PROC, cProc);
    RPROC(p)->self = sym;
    RBASIC(p)->flags |= FL_LAMBDA;
    return p;
}

VALUE make_lambda_from_method(VALUE m) {
    VALUE p = obj_alloc(T_PROC, cProc);
    RPROC(p)->self = m;
    RBASIC(p)->flags |= FL_LAMBDA | FL_FROMMETHOD;
    return p;
}

VALUE to_proc(VALUE v) {
    if (v == Qnil || PROC_P(v)) return v;
    if (SYMBOL_P(v)) return sym_to_proc(v);
    if (IS_T(v, T_METHOD)) return make_lambda_from_method(v);
    if (respond_to(v, id_to_proc, true)) {
        VALUE r = funcallv(v, id_to_proc, 0, 0, Qnil);
        if (r == Qundef) return Qundef;
        if (PROC_P(r)) return r;
    }
    return rb_raise(cTypeError, "wrong argument type %s (expected Proc)", obj_cname(v));
}

static VALUE vm_exec(void);

// calls a proc made from a Symbol or a Method
static VALUE call_cproc(VALUE proc, int argc, VALUE *argv, VALUE blk) {
    VALUE s = RPROC(proc)->self;
    if (SYMBOL_P(s)) {
        if (argc < 1) return rb_raise(cArgumentError, "no receiver given");
        return funcallv_pub(argv[0], SYM2ID(s), argc - 1, argv + 1, blk);
    }
    RMethod *m = RMETH(s);
    return call_method(m->recv, m->me, m->name, argc, argv, blk);
}

// pushes a frame for a proc; returns false on error
static bool push_proc_frame(VALUE proc, VALUE self, int argc, VALUE *argv, VALUE blk, Method *me, bool lambda,
                            int flags) {
    RProc *p = RPROC(proc);
    Iseq *is = p->iseq;
    if (!lambda) lambda = RBASIC(proc)->flags & FL_LAMBDA;
    VALUE env = env_new(is->nlocals, p->env);
    if (!bind_params(is, env, argc, argv, blk, lambda)) return false;
    Frame *f = push_frame(is, self, env, p->blk, me ? me : p->me, p->cref, F_BLOCK | flags | (lambda ? F_LAMBDA : 0));
    if (!f) return false;
    f->proc = proc;
    f->home = lambda ? f->id : p->home;
    f->brk = lambda ? p->brk : 0;
    if (me) f->home = f->id;
    return true;
}

VALUE proc_call_self(VALUE proc, VALUE self, int argc, VALUE *argv, VALUE blk, CRef *cref) {
    if (!RPROC(proc)->iseq) return call_cproc(proc, argc, argv, blk);
    if (!push_proc_frame(proc, self, argc, argv, blk, 0, false, F_ENTRY)) return Qundef;
    if (cref) cf->cref = cref;
    VALUE v = vm_exec();
    if (v == Qundef && unw.kind == U_BREAK && unw.tag == RPROC(proc)->brk && !(RBASIC(proc)->flags & FL_LAMBDA)) {
        // break out of a proc called from C: ends the call
    }
    return v;
}

VALUE yield(VALUE blk, int argc, VALUE *argv) {
    if (!PROC_P(blk)) return rb_raise(cLocalJumpError, "no block given (yield)");
    return proc_call_self(blk, RPROC(blk)->self, argc, argv, Qnil, 0);
}

VALUE yield1(VALUE blk, VALUE v) { return yield(blk, 1, &v); }

// --- method calls ---
static void cpush(Method *m) {
    if (nccalls < (int)(sizeof ccalls / sizeof *ccalls)) ccalls[nccalls] = (CCall){m, cf};
    nccalls++;
}

static VALUE call_cfunc(VALUE recv, Method *m, int argc, VALUE *argv, VALUE blk) {
    if (argc < m->min || (m->max >= 0 && argc > m->max)) {
        cpush(m);
        VALUE r = arity_error(argc, m->min, m->max);
        nccalls--;
        return r;
    }
    cpush(m);
    VALUE v = m->fn(recv, argc, argv, blk);
    nccalls--;
    return v;
}

VALUE call_method(VALUE recv, Method *m, ID mid, int argc, VALUE *argv, VALUE blk) {
    (void)mid;
    switch (m->kind) {
    case M_CFUNC: return call_cfunc(recv, m, argc, argv, blk);
    case M_ATTR_R:
        if (argc) return arity_error(argc, 0, 0);
        return ivar_get(recv, m->ivar);
    case M_ATTR_W:
        if (argc != 1) return arity_error(argc, 1, 1);
        CK(check_frozen(recv));
        return ivar_set(recv, m->ivar, argv[0]);
    case M_BMETHOD:
        if (!RPROC(m->proc)->iseq) return call_cproc(m->proc, argc, argv, blk);
        if (!push_proc_frame(m->proc, recv, argc, argv, blk, m, true, F_ENTRY)) return Qundef;
        return vm_exec();
    case M_ISEQ: {
        Iseq *is = m->iseq;
        VALUE env = env_new(is->nlocals, Qnil);
        if (!bind_params(is, env, argc, argv, blk, true)) return Qundef;
        if (!push_frame(is, recv, env, blk, m, m->cref, F_ENTRY)) return Qundef;
        return vm_exec();
    }
    }
    return rb_raise(cNoMethodError, "undefined method '%s'", id_name(mid));
}

static VALUE call_missing(VALUE recv, ID mid, int argc, VALUE *argv, VALUE blk, bool vcall, bool priv) {
    Method *mm = method_lookup(class_of(recv), id_method_missing);
    if (mm && !(mm->kind == M_CFUNC && mm->owner == cBasicObject)) {
        VALUE *args = xmalloc((argc + 1) * sizeof(VALUE));
        args[0] = ID2SYM(mid);
        memcpy(args + 1, argv, argc * sizeof(VALUE));
        VALUE a = ary_from(argc + 1, args);
        free(args);
        return call_method(recv, mm, id_method_missing, argc + 1, RARY(a)->ptr, blk);
    }
    return no_method_error(recv, mid, vcall, priv);
}

VALUE funcallv(VALUE recv, ID mid, int argc, VALUE *argv, VALUE blk) {
    Method *m = method_lookup(class_of(recv), mid);
    if (!m) return call_missing(recv, mid, argc, argv, blk, false, false);
    return call_method(recv, m, mid, argc, argv, blk);
}

VALUE funcallv_pub(VALUE recv, ID mid, int argc, VALUE *argv, VALUE blk) {
    Method *m = method_lookup(class_of(recv), mid);
    if (!m) return call_missing(recv, mid, argc, argv, blk, false, false);
    if (m->visi == VIS_PRIVATE) return no_method_error(recv, mid, false, true);
    return call_method(recv, m, mid, argc, argv, blk);
}

VALUE funcall(VALUE recv, ID mid, int argc, ...) {
    VALUE argv[8];
    va_list ap;
    va_start(ap, argc);
    for (int i = 0; i < argc && i < 8; i++) argv[i] = va_arg(ap, VALUE);
    va_end(ap);
    return funcallv(recv, mid, argc, argv, Qnil);
}

// --- constants ---
static bool lookup_const(Frame *f, ID id, VALUE *out) {
    for (CRef *c = f->cref; c && c->next; c = c->next)
        if (const_get_at(c->klass, id, out)) return true;
    VALUE k = f->cref ? f->cref->klass : cObject;
    VALUE anc = ancestors(k);
    for (long i = 0; i < RARY(anc)->len; i++)
        if (const_get_at(RARY(anc)->ptr[i], id, out)) return true;
    if (const_get_at(cObject, id, out)) return true;
    return false;
}

static VALUE const_missing(VALUE scope, ID id) {
    Method *m = method_lookup(class_of(scope), id_const_missing);
    if (m && m->kind != M_CFUNC) return call_method(scope, m, id_const_missing, 1, (VALUE[]){ID2SYM(id)}, Qnil);
    if (scope == cObject || !scope) return rb_raise(cNameError, "uninitialized constant %s", id_name(id));
    return rb_raise(cNameError, "uninitialized constant %s::%s", cname(scope), id_name(id));
}

static void name_class(VALUE v, VALUE under, ID id) {
    if (!CLASS_P(v) || CX(v)->name != Qnil) return;
    if (under == cObject || !under) CX(v)->name = str_cstr(id_name(id));
    else CX(v)->name = str_fmt("%s::%s", cname(under), id_name(id));
    CX(v)->lexparent = under;
}

// --- special variables ---
static VALUE get_gvar(ID id) {
    const char *s = id_name(id);
    if (s[1] && !s[2]) {
        switch (s[1]) {
        case '~': return last_match;
        case '!': return errinfo;
        case '&': return last_match == Qnil ? Qnil : match_group(last_match, 0);
        case '`': return last_match == Qnil ? Qnil : funcall(last_match, intern("pre_match"), 0);
        case '\'': return last_match == Qnil ? Qnil : funcall(last_match, intern("post_match"), 0);
        case '@': return errinfo == Qnil ? Qnil : funcall(errinfo, id_backtrace, 0);
        case '$': return INT2FIX(getpid());
        }
    }
    VALUE v;
    if (tbl_get(globals, id, &v)) return v;
    return Qnil;
}

static VALUE set_gvar(ID id, VALUE v) {
    const char *s = id_name(id);
    if (!strcmp(s, "$stdout")) {
        if (!respond_to(v, intern("write"), false))
            return rb_raise(cTypeError, "$stdout must have write method, %s given", obj_cname(v));
        v_stdout = v;
    }
    if (!strcmp(s, "$stderr")) v_stderr = v;
    if (!strcmp(s, "$~")) last_match = v;
    tbl_set(globals, id, v);
    return v;
}

static bool in_ensure(Frame *f) {
    long pc = f->pc - f->iseq->code;
    for (int i = 0; i < f->iseq->nh; i++) {
        Handler *h = &f->iseq->h[i];
        if (h->kind == H_ENSURE && pc >= h->start && pc < h->end) return true;
    }
    return false;
}

static VALUE case_eqq(VALUE pat, VALUE v) {
    if (CLASS_P(pat) && !method_lookup(singleton_class(pat), id_eqq)->iseq) {
        Method *m = method_lookup(class_of(pat), id_eqq);
        if (m->kind == M_CFUNC && m->owner == cModule) return BOOL(obj_is_kind_of(v, pat));
    }
    if (FIXNUM_P(pat) || SYMBOL_P(pat) || pat == Qnil || pat == Qtrue || pat == Qfalse) {
        if (pat == v) return Qtrue;
        if (FIXNUM_P(pat) && FLOAT_P(v)) return BOOL((double)FIX2LONG(pat) == FLOATV(v));
        if (!HEAP_P(v)) return Qfalse;
    }
    if (STRING_P(pat) && STRING_P(v)) return BOOL(str_eq(pat, v));
    return funcall(pat, id_eqq, 1, v);
}

static const char *defined_kind(Frame *f, int kind, ID id, VALUE recv) {
    switch (kind) {
    case D_IVAR: return ivar_defined(f->self, id) ? "instance-variable" : 0;
    case D_GVAR: {
        VALUE v;
        const char *s = id_name(id);
        if (!strcmp(s, "$~") || !strcmp(s, "$!") || !strcmp(s, "$stdout") || !strcmp(s, "$stderr")) return "global-variable";
        return tbl_get(globals, id, &v) ? "global-variable" : 0;
    }
    case D_CVAR: {
        VALUE k = f->cref ? f->cref->klass : cObject;
        if (RBASIC(k)->flags & FL_SINGLETON) k = CX(k)->attached;
        for (VALUE c = k; c && c != Qnil; c = CX(c)->super) {
            for (long i = 0; i < CX(c)->niv; i++)
                if (CX(c)->ivn[i] == id) return "class variable";
        }
        return 0;
    }
    case D_CONST: {
        VALUE v;
        return lookup_const(f, id, &v) ? "constant" : 0;
    }
    case D_FCALL: return method_lookup(class_of(f->self), id) ? "method" : 0;
    case D_CALL: {
        Method *m = method_lookup(class_of(recv), id);
        return m && m->visi != VIS_PRIVATE ? "method" : 0;
    }
    case D_YIELD: return f->block != Qnil ? "yield" : 0;
    case D_SUPER:
        if (!f->me) return 0;
        return method_lookup_super(class_of(f->self), f->me->owner, f->me->name) ? "super" : 0;
    }
    return 0;
}

static VALUE pack_unwind(void) {
    VALUE a = ary_new();
    ary_push(a, INT2FIX(unw.kind));
    ary_push(a, unw.val);
    ary_push(a, INT2FIX((intptr_t)unw.tag));
    ary_push(a, unw.ttag);
    return a;
}

#define PUSH(v) (*vsp++ = (v))
#define POP() (*--vsp)
#define TOP() (vsp[-1])

static VALUE opt_bin(int op, VALUE a, VALUE b, bool *done) {
    *done = true;
    if (FIXNUM_P(a) && FIXNUM_P(b)) {
        intptr_t x = FIX2LONG(a), y = FIX2LONG(b), r;
        switch (op) {
        case B_PLUS: r = x + y; return LONG2NUM(r);
        case B_MINUS: r = x - y; return LONG2NUM(r);
        case B_MUL:
            if (!__builtin_mul_overflow(x, y, &r) && FIXABLE(r)) return INT2FIX(r);
            break;
        case B_DIV:
            if (y == 0) break;
            r = x / y;
            if ((x % y != 0) && ((x < 0) != (y < 0))) r--;
            return LONG2NUM(r);
        case B_MOD:
            if (y == 0) break;
            r = x % y;
            if (r != 0 && ((r < 0) != (y < 0))) r += y;
            return INT2FIX(r);
        case B_LT: return BOOL(x < y);
        case B_LE: return BOOL(x <= y);
        case B_GT: return BOOL(x > y);
        case B_GE: return BOOL(x >= y);
        case B_EQ: return BOOL(x == y);
        case B_NEQ: return BOOL(x != y);
        case B_AND: return INT2FIX(x & y);
        case B_OR: return INT2FIX(x | y);
        }
    } else if (FLOAT_P(a) && (FLOAT_P(b) || FIXNUM_P(b))) {
        double x = FLOATV(a), y = FLOAT_P(b) ? FLOATV(b) : (double)FIX2LONG(b);
        switch (op) {
        case B_PLUS: return flo_new(x + y);
        case B_MINUS: return flo_new(x - y);
        case B_MUL: return flo_new(x * y);
        case B_DIV: return flo_new(x / y);
        case B_LT: return BOOL(x < y);
        case B_LE: return BOOL(x <= y);
        case B_GT: return BOOL(x > y);
        case B_GE: return BOOL(x >= y);
        case B_EQ: return BOOL(x == y);
        }
    } else if (FIXNUM_P(a) && FLOAT_P(b)) {
        double x = (double)FIX2LONG(a), y = FLOATV(b);
        switch (op) {
        case B_PLUS: return flo_new(x + y);
        case B_MINUS: return flo_new(x - y);
        case B_MUL: return flo_new(x * y);
        case B_DIV: return flo_new(x / y);
        case B_LT: return BOOL(x < y);
        case B_LE: return BOOL(x <= y);
        case B_GT: return BOOL(x > y);
        case B_GE: return BOOL(x >= y);
        case B_EQ: return BOOL(x == y);
        }
    } else if (op == B_AREF && ARRAY_P(a) && FIXNUM_P(b) && class_of(a) == cArray) {
        intptr_t i = FIX2LONG(b);
        if (i < 0) i += RARY(a)->len;
        return i >= 0 && i < RARY(a)->len ? RARY(a)->ptr[i] : Qnil;
    } else if (op == B_AREF && HASH_P(a) && class_of(a) == cHash) {
        return hash_aref(a, b);
    } else if (op == B_LTLT && ARRAY_P(a) && class_of(a) == cArray && !(RBASIC(a)->flags & FL_FROZEN)) {
        ary_push(a, b);
        return a;
    } else if ((op == B_EQ || op == B_NEQ) && SYMBOL_P(a)) {
        return BOOL((a == b) == (op == B_EQ));
    } else if ((op == B_EQ || op == B_NEQ) && STRING_P(a) && STRING_P(b) && class_of(a) == cString) {
        return BOOL(str_eq(a, b) == (op == B_EQ));
    }
    *done = false;
    return Qnil;
}

// the main loop: runs until the frame it was entered with leaves
static VALUE vm_exec(void) {
    char here;
    if (c_stack_top && c_stack_top - &here > 400 * 1024) {
        // too much C recursion (blocks called from C calling blocks ...)
        Frame *f = cf;
        vsp = f->bp;
        cf--;
        return rb_raise(cSystemStackError, "stack level too deep");
    }
    Frame *f = cf;
    const int32_t *ip = f->pc;
    VALUE v;
    for (;;) {
        f->pc = ip;
        int op = *ip;
        const int32_t *a = ip + 1;
        ip += op_len[op];
        switch (op) {
        case OP_NOP: break;
        case OP_PUTNIL: PUSH(Qnil); break;
        case OP_PUTTRUE: PUSH(Qtrue); break;
        case OP_PUTFALSE: PUSH(Qfalse); break;
        case OP_PUTSELF: PUSH(f->self); break;
        case OP_PUTOBJ: PUSH(f->iseq->lits[a[0]]); break;
        case OP_PUTSTR: {
            VALUE s = f->iseq->lits[a[0]];
            PUSH(str_new(RSTR(s)->ptr, RSTR(s)->len));
            break;
        }
        case OP_POP: vsp--; break;
        case OP_DUP: v = TOP(); PUSH(v); break;
        case OP_SWAP: v = vsp[-1]; vsp[-1] = vsp[-2]; vsp[-2] = v; break;
        case OP_TOPN: v = vsp[-1 - a[0]]; PUSH(v); break;
        case OP_SETN: vsp[-1 - a[0]] = vsp[-1]; break;
        case OP_ADJUST: v = POP(); vsp -= a[0]; PUSH(v); break;
        case OP_GETLOCAL: {
            VALUE e = f->env;
            for (int d = a[1]; d > 0; d--) e = RENV(e)->parent;
            v = RENV(e)->slots[a[0]];
            PUSH(v == Qundef ? Qnil : v);
            break;
        }
        case OP_SETLOCAL: {
            VALUE e = f->env;
            for (int d = a[1]; d > 0; d--) e = RENV(e)->parent;
            RENV(e)->slots[a[0]] = POP();
            break;
        }
        case OP_JUMP_IF_SET:
            if (RENV(f->env)->slots[a[0]] != Qundef) ip = f->iseq->code + a[1];
            break;
        case OP_GETIVAR: PUSH(ivar_get(f->self, a[0])); break;
        case OP_SETIVAR:
            v = POP();
            if (check_frozen(f->self) == Qundef) goto exc;
            ivar_set(f->self, a[0], v);
            break;
        case OP_GETCVAR: {
            VALUE k = f->cref ? f->cref->klass : cObject;
            if (RBASIC(k)->flags & FL_SINGLETON) k = CX(k)->attached;
            v = cvar_get(k, a[0]);
            if (v == Qundef) {
                rb_raise(cNameError, "uninitialized class variable %s in %s", id_name(a[0]), cname(k));
                goto exc;
            }
            PUSH(v);
            break;
        }
        case OP_SETCVAR: {
            VALUE k = f->cref ? f->cref->klass : cObject;
            if (RBASIC(k)->flags & FL_SINGLETON) k = CX(k)->attached;
            cvar_set(k, a[0], POP());
            break;
        }
        case OP_GETGVAR:
            v = get_gvar(a[0]);
            if (v == Qundef) goto exc;
            PUSH(v);
            break;
        case OP_SETGVAR:
            if (set_gvar(a[0], POP()) == Qundef) goto exc;
            break;
        case OP_GETCONST:
            if (!lookup_const(f, a[0], &v)) {
                v = const_missing(f->cref ? f->cref->klass : cObject, a[0]);
                if (v == Qundef) goto exc;
            }
            PUSH(v);
            break;
        case OP_GETCONST_TOP:
            if (!const_get_at(cObject, a[0], &v)) {
                if (const_missing(cObject, a[0]) == Qundef) goto exc;
            }
            PUSH(v);
            break;
        case OP_GETCONST_FROM: {
            VALUE scope = POP();
            if (!CLASS_P(scope)) {
                VALUE s = obj_inspect(scope);
                rb_raise(cTypeError, "%s is not a class/module", s == Qundef ? "?" : str_cz(s));
                goto exc;
            }
            v = const_lookup(scope, a[0], true);
            if (v == Qundef) {
                v = const_missing(scope, a[0]);
                if (v == Qundef) goto exc;
            }
            PUSH(v);
            break;
        }
        case OP_SETCONST: {
            VALUE k = f->cref ? f->cref->klass : cObject;
            v = POP();
            const_set(k, a[0], v);
            name_class(v, k, a[0]);
            break;
        }
        case OP_SETCONST_FROM: {
            VALUE scope = POP();
            v = POP();
            const_set(scope, a[0], v);
            name_class(v, scope, a[0]);
            break;
        }
        case OP_NEWARRAY: {
            v = ary_from(a[0], vsp - a[0]);
            vsp -= a[0];
            PUSH(v);
            break;
        }
        case OP_NEWHASH: {
            v = hash_new();
            for (int i = 0; i < a[0]; i += 2) {
                VALUE k = vsp[i - a[0]];
                if (STRING_P(k) && !FROZEN_P(k)) {
                    k = str_dup(k);
                    RBASIC(k)->flags |= FL_FROZEN;
                }
                if (hash_aset(v, k, vsp[i + 1 - a[0]]) == Qundef) goto exc;
            }
            vsp -= a[0];
            PUSH(v);
            break;
        }
        case OP_HASHSET: {
            VALUE val = POP(), k = POP();
            if (STRING_P(k) && !FROZEN_P(k)) {
                k = str_dup(k);
                RBASIC(k)->flags |= FL_FROZEN;
            }
            if (hash_aset(TOP(), k, val) == Qundef) goto exc;
            break;
        }
        case OP_HASHMERGE: {
            VALUE h = POP();
            if (h == Qnil) break;
            if (!HASH_P(h)) {
                VALUE c = respond_to(h, id_to_h, true) ? funcall(h, id_to_h, 0) : Qnil;
                if (c == Qundef) goto exc;
                if (!HASH_P(c)) {
                    rb_raise(cTypeError, "no implicit conversion of %s into Hash", obj_cname(h));
                    goto exc;
                }
                h = c;
            }
            HTab *t = RHASH(h)->t;
            for (long i = 0; t && i < t->len; i++)
                if (t->e[i].k != Qundef) hash_aset(TOP(), t->e[i].k, t->e[i].v);
            break;
        }
        case OP_NEWRANGE: {
            VALUE e = POP(), b = POP();
            v = range_new(b, e, a[0]);
            if (v == Qundef) goto exc;
            PUSH(v);
            break;
        }
        case OP_CONCATSTR: {
            long len = 0;
            for (int i = 0; i < a[0]; i++) len += RSTR(vsp[i - a[0]])->len;
            v = str_buf(len);
            for (int i = 0; i < a[0]; i++) str_append(v, vsp[i - a[0]]);
            vsp -= a[0];
            PUSH(v);
            break;
        }
        case OP_TOSTR:
            v = TOP();
            if (!STRING_P(v)) {
                VALUE s = obj_to_s(v);
                if (s == Qundef) goto exc;
                if (!STRING_P(s)) s = obj_inspect_default(v);
                TOP() = s;
            }
            break;
        case OP_SPLATARRAY:
            v = splat_to_ary(TOP());
            if (v == Qundef) goto exc;
            TOP() = v;
            break;
        case OP_CONCATARRAY: {
            VALUE b = POP();
            ary_concat(TOP(), b);
            break;
        }
        case OP_ARYPUSH:
            v = POP();
            ary_push(TOP(), v);
            break;
        case OP_EXPANDARRAY: {
            VALUE x = POP();
            VALUE arr = ARRAY_P(x) ? x : Qnil;
            if (arr == Qnil && x != Qnil) {
                arr = to_ary(x);
                if (arr == Qundef) goto exc;
                if (arr == Qnil) arr = ary_from(1, &x);
            }
            if (arr == Qnil) arr = ary_new();
            long len = RARY(arr)->len;
            int pre = a[0], splat = a[1], post = a[2];
            for (int i = post - 1; i >= 0; i--) {
                long k = splat ? len - post + i : pre + i;
                if (splat && k < pre) k = -1;
                PUSH(k >= 0 && k < len ? RARY(arr)->ptr[k] : Qnil);
            }
            if (splat) {
                long s = pre, e = len - post;
                if (s > len) s = len;
                if (e < s) e = s;
                v = ary_from(e - s, RARY(arr)->ptr + s);
                PUSH(v);
            }
            for (int i = pre - 1; i >= 0; i--) PUSH(i < len ? RARY(arr)->ptr[i] : Qnil);
            break;
        }
        case OP_JUMP: ip = f->iseq->code + a[0]; break;
        case OP_BRANCHIF:
            if (RTEST(POP())) ip = f->iseq->code + a[0];
            break;
        case OP_BRANCHUNLESS:
            if (!RTEST(POP())) ip = f->iseq->code + a[0];
            break;
        case OP_BRANCHNIL:
            if (TOP() == Qnil) ip = f->iseq->code + a[0];
            break;
        case OP_OPT_NOT: TOP() = BOOL(!RTEST(TOP())); break;
        case OP_OPT_BIN: {
            bool done;
            v = opt_bin(a[0], vsp[-2], vsp[-1], &done);
            if (done) {
                vsp -= 2;
                PUSH(v);
                break;
            }
            // the general case: a send of one argument
            ID mid = a[1];
            VALUE *argv = vsp - 1;
            VALUE recv = argv[-1];
            Method *m = method_lookup(class_of(recv), mid);
            if (!m) {
                v = call_missing(recv, mid, 1, argv, Qnil, false, false);
                if (v == Qundef) goto exc;
                vsp = argv - 1;
                PUSH(v);
                break;
            }
            if (m->kind == M_ISEQ) {
                Iseq *is = m->iseq;
                VALUE env = env_new(is->nlocals, Qnil);
                if (!bind_params(is, env, 1, argv, Qnil, true)) goto exc;
                vsp = argv - 1;
                if (!(f = push_frame(is, recv, env, Qnil, m, m->cref, 0))) {
                    f = cf;
                    goto exc;
                }
                ip = f->pc;
                break;
            }
            v = call_method(recv, m, mid, 1, argv, Qnil);
            if (v == Qundef) goto exc;
            vsp = argv - 1;
            PUSH(v);
            break;
        }
        case OP_SEND:
        case OP_SUPER:
        case OP_YIELD: {
            ID mid;
            int argc, flags, bi;
            if (op == OP_SEND) mid = a[0], argc = a[1], flags = a[2], bi = a[3];
            else if (op == OP_SUPER) mid = 0, argc = a[0], flags = a[1], bi = a[2];
            else mid = 0, argc = a[0], flags = a[1], bi = -1;
            VALUE blk = Qnil;
            if (flags & CF_BLOCKARG) {
                blk = to_proc(POP());
                if (blk == Qundef) goto exc;
            }
            if (flags & CF_SPLAT) {
                VALUE arr = POP();
                argc = RARY(arr)->len;
                if (vsp + argc + 16 >= vstack + VSTACK_SIZE) {
                    rb_raise(cSystemStackError, "stack level too deep");
                    goto exc;
                }
                memcpy(vsp, RARY(arr)->ptr, argc * sizeof(VALUE));
                vsp += argc;
            }
            VALUE *argv = vsp - argc;
            uint64_t brk = 0;
            if (bi >= 0) {
                blk = make_block(f, f->iseq->kids[bi]);
                brk = RPROC(blk)->brk;
            }
            VALUE recv;
            VALUE *base;
            Method *m;
            if (op == OP_YIELD) {
                VALUE b = f->block;
                if (!PROC_P(b)) {
                    rb_raise(cLocalJumpError, "no block given (yield)");
                    goto exc;
                }
                base = argv;
                if (!RPROC(b)->iseq) {
                    v = call_cproc(b, argc, argv, Qnil);
                    if (v == Qundef) goto exc;
                    vsp = base;
                    PUSH(v);
                    break;
                }
                if (!push_proc_frame(b, RPROC(b)->self, argc, argv, Qnil, 0, false, 0)) goto exc;
                // the args were copied into the env: drop them
                vsp = base;
                cf->bp = vsp;
                f = cf;
                ip = f->pc;
                break;
            }
            if (op == OP_SUPER) {
                recv = f->self;
                base = argv;
                if (!f->me) {
                    rb_raise(cRuntimeError, "super called outside of method");
                    goto exc;
                }
                mid = f->me->name;
                if (!(flags & CF_BLOCKARG) && bi < 0) blk = f->block;
                m = method_lookup_super(class_of(recv), f->me->owner, mid);
                if (!m) {
                    Method *mm = method_lookup(class_of(recv), id_method_missing);
                    if (mm && !(mm->kind == M_CFUNC && mm->owner == cBasicObject)) {
                        v = call_missing(recv, mid, argc, argv, blk, false, false);
                        if (v == Qundef) goto exc;
                        vsp = base;
                        PUSH(v);
                        break;
                    }
                    char buf[256];
                    rb_raise(cNoMethodError, "super: no superclass method '%s' for %s", id_name(mid),
                          recv_desc(recv, buf, sizeof buf));
                    goto exc;
                }
            } else {
                recv = argv[-1];
                base = argv - 1;
                m = method_lookup(class_of(recv), mid);
                if (!m) {
                    if (flags & CF_SAFE && recv == Qnil) {
                        vsp = base;
                        PUSH(Qnil);
                        break;
                    }
                    v = call_missing(recv, mid, argc, argv, blk, flags & CF_VCALL, false);
                    if (v == Qundef) {
                        if (unw.kind == U_BREAK && brk && unw.tag == brk) {
                            unw.kind = U_NONE;
                            v = unw.val;
                        } else goto exc;
                    }
                    vsp = base;
                    PUSH(v);
                    break;
                }
                if (m->visi != VIS_PUBLIC && !(flags & CF_FCALL)) {
                    bool ok = false;
                    if (m->visi == VIS_PROTECTED) ok = obj_is_kind_of(f->self, m->owner);
                    else {
                        // private setters may be called on self
                        const char *nm = id_name(mid);
                        ok = recv == f->self && nm[strlen(nm) - 1] == '=';
                    }
                    if (!ok) {
                        if (m->visi == VIS_PROTECTED) {
                            char buf[256];
                            rb_raise(cNoMethodError, "protected method '%s' called for %s", id_name(mid),
                                  recv_desc(recv, buf, sizeof buf));
                        } else no_method_error(recv, mid, false, true);
                        goto exc;
                    }
                }
            }
            switch (m->kind) {
            case M_ISEQ: {
                Iseq *is = m->iseq;
                VALUE env = env_new(is->nlocals, Qnil);
                if (!bind_params(is, env, argc, argv, blk, true)) goto exc;
                vsp = base;
                Frame *nf = push_frame(is, recv, env, blk, m, m->cref, 0);
                if (!nf) goto exc;
                nf->brk = brk;
                f = nf;
                ip = f->pc;
                break;
            }
            case M_BMETHOD:
                if (RPROC(m->proc)->iseq) {
                    if (!push_proc_frame(m->proc, recv, argc, argv, blk, m, true, 0)) goto exc;
                    cf->bp = base;
                    vsp = base;
                    f = cf;
                    ip = f->pc;
                    break;
                }
                /* fallthrough */
            default: {
                // Proc#call, yield and friends on a bytecode proc: run it in this loop
                if (m->kind == M_CFUNC && PROC_P(recv) && RPROC(recv)->iseq && m->owner == cProc &&
                    (mid == id_call || mid == intern("()") || mid == intern("yield") || mid == id_aref ||
                     mid == intern("==="))) {
                    if (!push_proc_frame(recv, RPROC(recv)->self, argc, argv, blk, 0, false, 0)) goto exc;
                    cf->bp = base;
                    vsp = base;
                    f = cf;
                    ip = f->pc;
                    break;
                }
                v = call_method(recv, m, mid, argc, argv, blk);
                if (v == Qundef) {
                    if (unw.kind == U_BREAK && brk && unw.tag == brk) {
                        unw.kind = U_NONE;
                        v = unw.val;
                    } else goto exc;
                }
                vsp = base;
                PUSH(v);
                break;
            }
            }
            break;
        }
        case OP_LEAVE:
            v = POP();
        leave:
            vsp = f->bp;
            {
                int fl = f->flags;
                cf--;
                if (fl & F_ENTRY) return v;
            }
            f = cf;
            ip = f->pc + op_len[*f->pc];
            PUSH(v);
            break;
        case OP_RETURN:
            v = POP();
            if (f->home == f->id && !in_ensure(f)) goto leave;
            if (f->home != f->id) {
                // is the method still running?
                bool alive = false;
                for (Frame *g = cf; g >= frames; g--)
                    if (g->id == f->home) alive = true;
                if (!alive) {
                    if (f->flags & F_BLOCK && !(f->flags & F_LAMBDA)) {
                        // a proc whose method has returned: return from the proc
                        goto leave;
                    }
                }
            }
            unw.kind = U_RETURN;
            unw.val = v;
            unw.tag = f->home;
            goto exc;
        case OP_BREAK:
            v = POP();
            if (f->flags & F_LAMBDA) goto leave;
            unw.kind = U_BREAK;
            unw.val = v;
            unw.tag = PROC_P(f->proc) ? RPROC(f->proc)->brk : 0;
            goto exc;
        case OP_NEXT:
            v = POP();
            if (!in_ensure(f)) goto leave;
            unw.kind = U_NEXT;
            unw.val = v;
            unw.tag = f->id;
            goto exc;
        case OP_RERAISE:
            v = POP();
            unw.kind = U_RAISE;
            unw.val = v;
            goto exc;
        case OP_ENSURE_END: {
            VALUE saved = RENV(f->env)->slots[a[0]];
            if (ARRAY_P(saved)) {
                unw.kind = FIX2LONG(RARY(saved)->ptr[0]);
                unw.val = RARY(saved)->ptr[1];
                unw.tag = (uint64_t)FIX2LONG(RARY(saved)->ptr[2]);
                unw.ttag = RARY(saved)->ptr[3];
                RENV(f->env)->slots[a[0]] = Qnil;
                goto exc;
            }
            break;
        }
        case OP_DEFMETHOD:
        case OP_DEFSMETHOD: {
            Iseq *is = f->iseq->kids[a[1]];
            VALUE klass;
            int visi = VIS_PUBLIC;
            if (op == OP_DEFSMETHOD) {
                VALUE obj = POP();
                klass = singleton_class(obj);
                if (klass == Qundef) goto exc;
            } else {
                if (f->iseq->type == IS_METHOD || (f->me && f->iseq->type == IS_BLOCK)) klass = obj_class(f->self);
                else klass = f->cref ? f->cref->klass : cObject;
                if (f->cref) visi = f->cref->visi;
                if (f->cref == top_cref) visi = VIS_PRIVATE;
            }
            Method *m = method_entry_new(M_ISEQ, a[0], klass);
            m->iseq = is;
            m->cref = f->cref;
            m->visi = visi == VIS_MODFUNC ? VIS_PRIVATE : visi;
            const char *nm = id_name(a[0]);
            if (!strcmp(nm, "initialize") || !strcmp(nm, "initialize_copy") || !strcmp(nm, "respond_to_missing?"))
                m->visi = VIS_PRIVATE;
            method_add(klass, a[0], m);
            if (visi == VIS_MODFUNC) {
                Method *s = method_entry_new(M_ISEQ, a[0], singleton_class(klass));
                s->iseq = is;
                s->cref = f->cref;
                method_add(singleton_class(klass), a[0], s);
            }
            PUSH(ID2SYM(a[0]));
            break;
        }
        case OP_DEFCLASS: {
            int fl = a[2];
            VALUE super = (fl & DC_SUPER) ? POP() : Qundef;
            VALUE scope = (fl & DC_SCOPE) ? POP() : (f->cref ? f->cref->klass : cObject);
            ID id = a[0];
            VALUE klass;
            if (super != Qundef && !(CLASS_P(super) && !(RBASIC(super)->flags & FL_MODULE))) {
                rb_raise(cTypeError, "superclass must be an instance of Class (given an instance of %s)",
                      obj_cname(super));
                goto exc;
            }
            bool found = (fl & DC_SCOPE) ? const_get_at(scope, id, &klass) : const_get_at(scope, id, &klass);
            if (!found && !(fl & DC_SCOPE) && scope == cObject) found = false;
            if (found) {
                if (!CLASS_P(klass) || (!!(RBASIC(klass)->flags & FL_MODULE) != !!(fl & DC_MODULE))) {
                    rb_raise(cTypeError, "%s is not a %s", id_name(id), (fl & DC_MODULE) ? "module" : "class");
                    goto exc;
                }
                if (super != Qundef && CX(klass)->super != super) {
                    VALUE real = CX(klass)->super;
                    while (real != Qnil && (RBASIC(real)->flags & FL_SINGLETON)) real = CX(real)->super;
                    if (real != super) {
                        rb_raise(cTypeError, "superclass mismatch for class %s", id_name(id));
                        goto exc;
                    }
                }
            } else if (fl & DC_MODULE) {
                klass = module_new(0, Qnil);
                const_set(scope, id, klass);
                name_class(klass, scope, id);
            } else {
                VALUE sup = super == Qundef ? cObject : super;
                klass = class_new(sup, 0, Qnil);
                const_set(scope, id, klass);
                name_class(klass, scope, id);
                Method *ih = method_lookup(class_of(sup), id_inherited);
                if (ih && ih->kind != M_CFUNC) {
                    if (call_method(sup, ih, id_inherited, 1, &klass, Qnil) == Qundef) goto exc;
                }
            }
            goto class_body;
        case OP_SCLASS:
            klass = singleton_class(POP());
            if (klass == Qundef) goto exc;
        class_body: {
            Iseq *is = f->iseq->kids[op == OP_SCLASS ? a[0] : a[1]];
            CRef *cr = xcalloc(1, sizeof *cr);
            cr->klass = klass;
            cr->next = f->cref;
            VALUE env = env_new(is->nlocals, Qnil);
            Frame *nf = push_frame(is, klass, env, Qnil, 0, cr, F_CLASS);
            if (!nf) goto exc;
            f = nf;
            ip = f->pc;
        }
            break;
        }
        case OP_LAMBDA:
            v = make_block(f, f->iseq->kids[a[0]]);
            RBASIC(v)->flags |= FL_LAMBDA;
            PUSH(v);
            break;
        case OP_DEFINED: {
            VALUE recv = a[0] == D_CALL ? POP() : Qnil;
            const char *s = defined_kind(f, a[0], a[1], recv);
            PUSH(s ? str_cstr(s) : Qnil);
            break;
        }
        case OP_GETSPECIAL:
            PUSH(last_match == Qnil ? Qnil : match_group(last_match, a[0]));
            break;
        case OP_CHECKMATCH: {
            VALUE pat = POP();
            VALUE subj = TOP();
            if (a[0]) {
                VALUE arr = splat_to_ary(pat);
                if (arr == Qundef) goto exc;
                v = Qfalse;
                for (long i = 0; i < RARY(arr)->len; i++) {
                    VALUE r = case_eqq(RARY(arr)->ptr[i], subj);
                    if (r == Qundef) goto exc;
                    if (RTEST(r)) {
                        v = Qtrue;
                        break;
                    }
                }
            } else {
                v = case_eqq(pat, subj);
                if (v == Qundef) goto exc;
            }
            PUSH(v);
            break;
        }
        case OP_ALIAS: {
            VALUE klass = f->cref ? f->cref->klass : cObject;
            if (f->iseq->type == IS_METHOD) klass = obj_class(f->self);
            const char *nn = id_name(a[0]);
            if (nn[0] == '$') {
                tbl_set(globals, a[0], get_gvar(a[1]));
                PUSH(Qnil);
                break;
            }
            Method *m = method_lookup(klass, a[1]);
            if (!m) {
                rb_raise(cNameError, "undefined method '%s' for class '%s'", id_name(a[1]), cname(klass));
                goto exc;
            }
            Method *c = xmalloc(sizeof *c);
            *c = *m;
            method_add(klass, a[0], c);
            PUSH(Qnil);
            break;
        }
        case OP_UNDEF: {
            VALUE klass = f->cref ? f->cref->klass : cObject;
            if (!method_lookup(klass, a[0])) {
                rb_raise(cNameError, "undefined method '%s' for class '%s'", id_name(a[0]), cname(klass));
                goto exc;
            }
            method_add(klass, a[0], method_entry_new(M_UNDEF, a[0], klass));
            PUSH(Qnil);
            break;
        }
        case OP_XSTR:
            rb_raise(cNotImplementedError, "backticks are not supported");
            goto exc;
        default:
            fprintf(stderr, "ruby: bad instruction %d\n", op);
            abort();
        }
        continue;

    exc:
        // unwinding: find a handler in this frame or leave it
        for (;;) {
            f = cf;
            Iseq *is = f->iseq;
            long pc = f->pc - is->code;
            bool handled = false;
            for (int i = 0; i < is->nh; i++) {
                Handler *h = &is->h[i];
                if (pc < h->start || pc >= h->end) continue;
                if (h->kind == H_RESCUE && unw.kind == U_RAISE) {
                    VALUE e = unw.val;
                    unw.kind = U_NONE;
                    unw.val = Qnil;
                    errinfo = e;
                    vsp = f->bp + h->sp;
                    PUSH(e);
                    ip = is->code + h->pc;
                    handled = true;
                    break;
                }
                if (h->kind == H_ENSURE) {
                    VALUE saved = pack_unwind();
                    RENV(f->env)->slots[h->slot] = saved;
                    unw.kind = U_NONE;
                    unw.val = Qnil;
                    vsp = f->bp + h->sp;
                    ip = is->code + h->pc;
                    handled = true;
                    break;
                }
            }
            if (handled) break;
            if ((unw.kind == U_RETURN || unw.kind == U_NEXT) && f->id == unw.tag) {
                v = unw.val;
                unw.kind = U_NONE;
                unw.val = Qnil;
                goto leave;
            }
            if (unw.kind == U_BREAK && f->brk && f->brk == unw.tag) {
                v = unw.val;
                unw.kind = U_NONE;
                unw.val = Qnil;
                goto leave;
            }
            vsp = f->bp;
            int fl = f->flags;
            cf--;
            if (fl & F_ENTRY) return Qundef;
        }
    }
}

VALUE vm_run_iseq(Iseq *is, VALUE self, CRef *cref) {
    if (vm_dump) {
        iseq_dump(is, stdout);
        return Qnil;
    }
    VALUE env = env_new(is->nlocals, Qnil);
    if (!push_frame(is, self, env, Qnil, 0, cref, F_ENTRY)) return Qundef;
    return vm_exec();
}

VALUE eval_string(const char *src, long len, const char *file, int line, VALUE self, CRef *cref) {
    VALUE err;
    Iseq *is = compile_program(src, len, file, line, &err);
    if (!is) return raise_exc(exc_new_str(cSyntaxError, err));
    VALUE env = env_new(is->nlocals, Qnil);
    if (!push_frame(is, self, env, Qnil, cf >= frames ? cf->me : 0, cref ? cref : top_cref, F_ENTRY)) return Qundef;
    cf->flags |= F_CLASS;
    return vm_exec();
}

VALUE load_file(const char *path, bool wrap) {
    (void)wrap;
    FILE *fp = fopen(path, "r");
    if (!fp) return rb_raise(cLoadError, "cannot load such file -- %s", path);
    long cap = 4096, n = 0;
    char *buf = xmalloc(cap);
    size_t r;
    while ((r = fread(buf + n, 1, cap - n, fp)) > 0) {
        n += r;
        if (n == cap) buf = xrealloc(buf, cap *= 2);
    }
    fclose(fp);
    char *file = xmalloc(strlen(path) + 1);
    strcpy(file, path);
    VALUE err;
    Iseq *is = compile_program(buf, n, file, 1, &err);
    free(buf);
    if (!is) return raise_exc(exc_new_str(cSyntaxError, err));
    VALUE env = env_new(is->nlocals, Qnil);
    if (vm_dump) {
        iseq_dump(is, stdout);
        return Qtrue;
    }
    if (!push_frame(is, main_obj, env, Qnil, 0, top_cref, F_ENTRY)) return Qundef;
    VALUE v = vm_exec();
    if (v == Qundef) return Qundef;
    return Qtrue;
}

void error_print(VALUE exc) {
    flush_stdout();
    VALUE bt = ivar_get(exc, intern("@__backtrace"));
    VALUE msg = funcall(exc, id_message, 0);
    if (msg == Qundef) {
        unw.kind = U_NONE;
        msg = str_cstr("");
    }
    if (!STRING_P(msg)) msg = obj_to_s(msg);
    if (msg == Qundef || !STRING_P(msg)) {
        unw.kind = U_NONE;
        msg = str_cstr("");
    }
    const char *cn = obj_cname(exc);
    const char *where = ARRAY_P(bt) && RARY(bt)->len ? str_cz(RARY(bt)->ptr[0]) : "ruby";
    if (RSTR(msg)->len == 0) fprintf(stderr, "%s: unhandled exception\n", where);
    else {
        const char *m = str_cz(msg);
        const char *nl = strchr(m, '\n');
        if (nl) fprintf(stderr, "%s: %.*s (%s)%s\n", where, (int)(nl - m), m, cn, nl);
        else fprintf(stderr, "%s: %s (%s)\n", where, m, cn);
    }
    if (ARRAY_P(bt))
        for (long i = 1; i < RARY(bt)->len; i++) fprintf(stderr, "\tfrom %s\n", str_cz(RARY(bt)->ptr[i]));
    fflush(stderr);
}

VALUE get_gvar_c(const char *name) { return get_gvar(intern(name)); }
VALUE set_gvar_c(const char *name, VALUE v) {
    if (!globals) globals = tbl_new();
    tbl_set(globals, intern(name), v);
    if (!strcmp(name, "$stdout")) v_stdout = v;
    if (!strcmp(name, "$stderr")) v_stderr = v;
    return v;
}
