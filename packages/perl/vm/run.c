// The virtual machine: a stack of values, a stack of marks (where each list
// starts), call frames with their pads, a save stack for `local`, and eval
// records for die.

typedef struct Frame {
    Proto *p;
    CV *cv;
    int pc;
    Obj **pad;
    uint8_t *intro;
    AV *args;
    int ctx;
    size_t base_sp, base_mark, base_save;
    bool stop;    // run() returns when this frame returns
    bool is_eval; // eval BLOCK or eval STRING
    const char *pkg;
    int line;     // the caller's line (for caller())
    const char *callfile;
} Frame;

enum { SAVE_GVSV, SAVE_GVAV, SAVE_GVHV, SAVE_HELEM, SAVE_AELEM, SAVE_GVCV };

typedef struct Save {
    int kind;
    void *a;
    char *key;
    size_t klen;
    int64_t idx;
    Obj *old; // NULL: the element did not exist
} Save;

typedef struct EvalRec {
    int frame; // index of the eval's frame
    size_t sp, nmark, nsave;
    jmp_buf *jb;
    int ctx;
} EvalRec;

typedef struct VM {
    Obj **stack;
    size_t sp, cap;
    size_t *marks;
    size_t nmark, capmark;
    Frame *frames;
    int nframe, capframe;
    Save *save;
    size_t nsave, capsave;
    EvalRec *evals;
    int neval, capeval;
    jmp_buf *jb;
    int cur_pc;
    bool started;
    int exiting; // 1 running END blocks, 2 global destruction
    int in_die_handler;
} VM;

static VM vm;
static SV *sv_yes, *sv_no, *sv_undef_ro;
static GV *errgv; // *@
#define errsv gv_sv(errgv) // $@ (local $@ replaces the scalar)

static void die_sv(SV *err);
static void run(void);
static void call_cv(CV *cv, AV *args, int ctx, bool share_args);
static void print_warning(const char *msg, size_t len);

// --- the stack ---------------------------------------------------------------

static inline void push(Obj *o) {
    if (vm.sp == vm.cap) {
        vm.cap = vm.cap ? vm.cap * 2 : 1024;
        vm.stack = xrealloc(vm.stack, vm.cap * sizeof(Obj *));
    }
    vm.stack[vm.sp++] = o;
}

#define PUSH(x) push((Obj *)(x))
#define PUSHINC(x) push(inc((Obj *)(x)))

static inline Obj *pop(void) { return vm.stack[--vm.sp]; }
static inline SV *pops(void) { return (SV *)vm.stack[--vm.sp]; }
static inline Obj *top(void) { return vm.stack[vm.sp - 1]; }

static inline void pushmark(void) {
    if (vm.nmark == vm.capmark) {
        vm.capmark = vm.capmark ? vm.capmark * 2 : 256;
        vm.marks = xrealloc(vm.marks, vm.capmark * sizeof(size_t));
    }
    vm.marks[vm.nmark++] = vm.sp;
}

static inline size_t popmark(void) { return vm.marks[--vm.nmark]; }

static void drop_to(size_t sp) {
    while (vm.sp > sp) DEC(vm.stack[--vm.sp]);
}

static SV *as_sv(Obj *o) {
    if (o->kind == K_SV) return (SV *)o;
    // an aggregate where a scalar was expected: its count
    if (o->kind == K_AV) return sv_iv(((AV *)o)->len);
    if (o->kind == K_HV) return sv_iv(((HV *)o)->n);
    return sv_rv(o);
}

// --- line numbers and errors -------------------------------------------------

static int cur_line_of(Frame *f, int pc) {
    if (!f || !f->p || pc < 0 || pc >= f->p->ncode) return 0;
    return f->p->lines[pc];
}

static Frame *cur_frame(void) { return vm.nframe ? &vm.frames[vm.nframe - 1] : NULL; }

static void where(char *buf, size_t n) {
    Frame *f = cur_frame();
    if (!f) {
        buf[0] = 0;
        return;
    }
    int line = cur_line_of(f, vm.cur_pc);
    SV *dot = gv_fetchs("main::.")->sv;
    if (dot && sv_defined(dot) && sv_ivval(dot) > 0) {
        // the last handle read
        extern const char *last_read_name;
        snprintf(buf, n, " at %s line %d, <%s> line %lld.\n", f->p->file, line,
                 last_read_name ? last_read_name : "STDIN", (long long)sv_ivval(dot));
    } else
        snprintf(buf, n, " at %s line %d.\n", f->p->file, line);
}

const char *last_read_name;

static void die_fmt(const char *fmt, ...) {
    char msg[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    size_t l = strlen(msg);
    if (l == 0 || msg[l - 1] != '\n') {
        char w[512];
        where(w, sizeof w);
        if (!w[0]) snprintf(w, sizeof w, ".\n");
        strncat(msg, w, sizeof msg - l - 1);
    }
    die_sv(sv_pv(msg));
}

static void warn_fmt(const char *fmt, ...) {
    char msg[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    size_t l = strlen(msg);
    if (l == 0 || msg[l - 1] != '\n') {
        char w[512];
        where(w, sizeof w);
        strncat(msg, w, sizeof msg - l - 1);
    }
    print_warning(msg, strlen(msg));
}

// --- the save stack (local) --------------------------------------------------

static void save_push(int kind, void *a, Obj *old) {
    if (vm.nsave == vm.capsave) {
        vm.capsave = vm.capsave ? vm.capsave * 2 : 64;
        vm.save = xrealloc(vm.save, vm.capsave * sizeof(Save));
    }
    Save *s = &vm.save[vm.nsave++];
    memset(s, 0, sizeof *s);
    s->kind = kind;
    s->a = a;
    s->old = old;
}

static void save_restore(size_t to) {
    while (vm.nsave > to) {
        Save s = vm.save[--vm.nsave];
        switch (s.kind) {
        case SAVE_GVSV: {
            GV *g = s.a;
            SV *cur = g->sv;
            g->sv = (SV *)s.old;
            DEC(cur);
            break;
        }
        case SAVE_GVAV: {
            GV *g = s.a;
            AV *cur = g->av;
            g->av = (AV *)s.old;
            DEC(cur);
            break;
        }
        case SAVE_GVHV: {
            GV *g = s.a;
            HV *cur = g->hv;
            g->hv = (HV *)s.old;
            DEC(cur);
            break;
        }
        case SAVE_GVCV: {
            GV *g = s.a;
            CV *cur = g->cv;
            g->cv = (CV *)s.old;
            DEC(cur);
            break;
        }
        case SAVE_HELEM: {
            HV *h = s.a;
            if (s.old)
                hv_store(h, s.key, s.klen, (SV *)s.old);
            else {
                SV *d = hv_delete(h, s.key, s.klen);
                DEC(d);
            }
            free(s.key);
            DEC(h);
            break;
        }
        case SAVE_AELEM: {
            AV *a = s.a;
            if (s.old) av_store(a, s.idx, (SV *)s.old);
            else av_store(a, s.idx, NULL);
            DEC(a);
            break;
        }
        }
    }
}

// --- frames ------------------------------------------------------------------

static Frame *frame_push(Proto *p, CV *cv, AV *args, int ctx) {
    if (vm.nframe == vm.capframe) {
        vm.capframe = vm.capframe ? vm.capframe * 2 : 64;
        vm.frames = xrealloc(vm.frames, vm.capframe * sizeof(Frame));
    }
    if (vm.nframe > 5000) die_fmt("Deep recursion limit exceeded");
    Frame *caller = cur_frame();
    Frame *f = &vm.frames[vm.nframe++];
    memset(f, 0, sizeof *f);
    f->p = p;
    f->cv = cv;
    f->args = args;
    f->ctx = ctx;
    f->pkg = p->pkg;
    f->base_sp = vm.sp;
    f->base_mark = vm.nmark;
    f->base_save = vm.nsave;
    if (caller) {
        f->line = cur_line_of(caller, vm.cur_pc);
        f->callfile = caller->p->file;
    }
    if (p->npad) {
        f->pad = xmalloc(p->npad * sizeof(Obj *));
        f->intro = xcalloc(p->npad, 1);
        for (int i = 0; i < p->npad; i++) {
            char k = p->padkind[i];
            f->pad[i] = k == '$' ? (Obj *)sv_new() : k == '@' ? (Obj *)av_new() : k == '%' ? (Obj *)hv_new() : NULL;
        }
    }
    return f;
}

static void frame_pop(void) {
    Frame *f = &vm.frames[--vm.nframe];
    // pads hold the lexicals: dropping them may run DESTROY
    Obj **pad = f->pad;
    int n = f->p->npad;
    AV *args = f->args;
    CV *cv = f->cv;
    uint8_t *intro = f->intro;
    for (int i = 0; i < n; i++) DEC(pad[i]);
    free(pad);
    free(intro);
    DEC(args);
    DEC(cv);
}

static SV *pad_sv(Frame *f, int slot);
static void bind_captures(CV *cv, Frame *f) {
    Proto *p = cv->p;
    for (int i = 0; i < p->ncaps; i++) {
        CapDesc *c = &p->caps[i];
        Obj *o = c->from_pad ? (Obj *)pad_sv(f, c->idx) : (f->cv ? f->cv->caps[c->idx] : NULL);
        if (!o) o = c->kind == '$' ? (Obj *)sv_new() : c->kind == '@' ? (Obj *)av_new() : (Obj *)hv_new();
        else INC(o);
        DEC(cv->caps[i]);
        cv->caps[i] = o;
    }
}

static CV *make_closure(Proto *p, Frame *f) {
    CV *cv = cv_new();
    cv->p = p;
    cv->name = p->name;
    cv->pkg = p->pkg;
    cv->ncaps = p->ncaps;
    cv->caps = xcalloc(p->ncaps ? p->ncaps : 1, sizeof(Obj *));
    bind_captures(cv, f);
    return cv;
}

// --- END blocks --------------------------------------------------------------

static Proto **end_blocks;
static int nend;

static void register_end_block(Proto *p) {
    end_blocks = xrealloc(end_blocks, (nend + 1) * sizeof(Proto *));
    end_blocks[nend++] = p;
}

static void run_end_blocks(void) {
    while (nend > 0) {
        Proto *p = end_blocks[--nend];
        CV *cv = cv_new();
        cv->p = p;
        cv->name = "END";
        cv->caps = xcalloc(p->ncaps ? p->ncaps : 1, sizeof(Obj *));
        cv->ncaps = p->ncaps;
        for (int i = 0; i < p->ncaps; i++) cv->caps[i] = (Obj *)sv_new();
        if (vm.nframe) bind_captures(cv, &vm.frames[0]);
        pushmark();
        call_cv(cv, av_new(), CTX_VOID, false);
        DEC(cv);
    }
}

static void flush_all(void);

static void perl_exit(int code) {
    if (!vm.exiting) {
        vm.exiting = true;
        run_end_blocks();
    }
    flush_all();
    exit(code);
}

// --- die and eval ------------------------------------------------------------

static void print_warning(const char *msg, size_t len) {
    HV *sig = global_hv("main::SIG");
    SV *h = hv_fetchs(sig, "__WARN__");
    if (h && (h->f & F_ROK) && h->rv->kind == K_CV && !vm.in_die_handler) {
        vm.in_die_handler++;
        pushmark();
        PUSH(sv_pvn(msg, len));
        AV *args = av_new();
        av_push(args, pops());
        popmark();
        call_cv((CV *)h->rv, args, CTX_VOID, false);
        vm.in_die_handler--;
        return;
    }
    fflush(stdout);
    fwrite(msg, 1, len, stderr);
    fflush(stderr);
}

static void die_sv(SV *err) {
    // $SIG{__DIE__} sees the error first
    HV *sig = global_hv("main::SIG");
    SV *h = hv_fetchs(sig, "__DIE__");
    if (h && (h->f & F_ROK) && h->rv->kind == K_CV && !vm.in_die_handler) {
        vm.in_die_handler++;
        AV *args = av_new();
        av_push(args, sv_copy(err));
        pushmark();
        call_cv((CV *)h->rv, args, CTX_VOID, false);
        vm.in_die_handler--;
    }
    if (vm.neval == 0 || !vm.started) {
        size_t l;
        const char *s = sv_str(err, &l);
        fflush(stdout);
        fwrite(s, 1, l, stderr);
        fflush(stderr);
        perl_exit(errno && 0 ? errno : 255);
    }
    EvalRec e = vm.evals[--vm.neval];
    while (vm.nframe > e.frame) frame_pop();
    save_restore(e.nsave);
    drop_to(e.sp);
    vm.nmark = e.nmark;
    sv_set(errsv, err);
    DEC(err);
    if (e.ctx == CTX_SCALAR) PUSH(sv_new());
    longjmp(*e.jb, 1);
}

static void eval_push(int frame, int ctx) {
    if (vm.neval == vm.capeval) {
        vm.capeval = vm.capeval ? vm.capeval * 2 : 16;
        vm.evals = xrealloc(vm.evals, vm.capeval * sizeof(EvalRec));
    }
    EvalRec *e = &vm.evals[vm.neval++];
    e->frame = frame;
    e->sp = vm.sp;
    e->nmark = vm.nmark;
    e->nsave = vm.nsave;
    e->jb = vm.jb;
    e->ctx = ctx;
}

// --- packages, methods, overloading ------------------------------------------

static CV *find_method_in(const char *pkg, const char *name, int depth) {
    if (depth > 100) return NULL;
    char full[512];
    snprintf(full, sizeof full, "%s::%s", pkg, name);
    GV *g = gv_lookup(full, strlen(full), false);
    if (g && g->cv && (g->cv->p || g->cv->fn || g->cv->constval)) return g->cv;
    snprintf(full, sizeof full, "%s::ISA", pkg);
    GV *isa = gv_lookup(full, strlen(full), false);
    if (isa && isa->av) {
        AV *a = isa->av;
        for (size_t i = 0; i < a->len; i++) {
            SV *p = a->a[a->off + i];
            if (!p) continue;
            const char *pn = sv_str(p, NULL);
            CV *c = find_method_in(intern(pn), name, depth + 1);
            if (c) return c;
        }
    }
    return NULL;
}

static CV *find_method(const char *pkg, const char *name) {
    CV *c = find_method_in(pkg, name, 0);
    if (c) return c;
    return find_method_in("UNIVERSAL", name, 0);
}

static bool pkg_isa(const char *pkg, const char *want, int depth) {
    if (!strcmp(pkg, want)) return true;
    if (depth > 100) return false;
    char full[512];
    snprintf(full, sizeof full, "%s::ISA", pkg);
    GV *isa = gv_lookup(full, strlen(full), false);
    if (isa && isa->av) {
        AV *a = isa->av;
        for (size_t i = 0; i < a->len; i++) {
            SV *p = a->a[a->off + i];
            if (p && pkg_isa(intern(sv_str(p, NULL)), want, depth + 1)) return true;
        }
    }
    return false;
}

// the overload table of a package: %{"Pkg::(("} keeps op => code
static HV *overload_table(const char *pkg, int depth) {
    if (depth > 50) return NULL;
    char full[512];
    snprintf(full, sizeof full, "%s::((", pkg);
    GV *g = gv_lookup(full, strlen(full), false);
    if (g && g->hv) return g->hv;
    snprintf(full, sizeof full, "%s::ISA", pkg);
    GV *isa = gv_lookup(full, strlen(full), false);
    if (isa && isa->av)
        for (size_t i = 0; i < isa->av->len; i++) {
            SV *p = isa->av->a[isa->av->off + i];
            if (!p) continue;
            HV *h = overload_table(intern(sv_str(p, NULL)), depth + 1);
            if (h) return h;
        }
    return NULL;
}

static bool any_overload; // set by `use overload`: skips the lookups otherwise

static bool has_overload(SV *sv) {
    return any_overload && (sv->f & F_ROK) && sv->rv->blessed && overload_table(sv->rv->blessed, 0);
}

static CV *overload_method(SV *sv, const char *op) {
    if (!has_overload(sv)) return NULL;
    HV *t = overload_table(sv->rv->blessed, 0);
    SV *m = hv_fetchs(t, op);
    if (m && (m->f & F_ROK) && m->rv->kind == K_CV) return (CV *)m->rv;
    return NULL;
}

// calls an overload handler: (obj, other, swapped); returns the result (owned)
static SV *call_overload(CV *cv, SV *a, SV *b, bool swapped) {
    AV *args = av_new();
    av_push(args, (SV *)inc((Obj *)a));
    av_push(args, b ? (SV *)inc((Obj *)b) : sv_new());
    av_push(args, swapped ? sv_iv(1) : sv_pvn("", 0));
    pushmark();
    call_cv(cv, args, CTX_SCALAR, false);
    return pops();
}

static int in_overload_str;

static const char *overload_str(SV *sv, size_t *len) {
    CV *m = overload_method(sv, "\"\"");
    if (!m || in_overload_str > 20) return NULL;
    in_overload_str++;
    SV *r = call_overload(m, sv, NULL, false);
    in_overload_str--;
    // keep the string alive in a ring of results
    static SV *ring[8];
    static int ri;
    ri = (ri + 1) & 7;
    DEC(ring[ri]);
    ring[ri] = sv_new();
    size_t l;
    const char *s = sv_str(r, &l);
    sv_set_pvn(ring[ri], s, l);
    DEC(r);
    *len = ring[ri]->len;
    return ring[ri]->pv;
}

static double sv_overload_num(SV *s) {
    CV *m = overload_method(s, "0+");
    if (!m) m = overload_method(s, "\"\"");
    if (!m) return (double)(uintptr_t)s->rv;
    SV *r = call_overload(m, s, NULL, false);
    double d = (r->f & F_ROK) ? (double)(uintptr_t)r->rv : sv_nvval(r);
    DEC(r);
    return d;
}

static bool sv_overload_bool(SV *s, bool *out) {
    CV *m = overload_method(s, "bool");
    if (!m) {
        m = overload_method(s, "\"\"");
        if (!m) return false;
    }
    SV *r = call_overload(m, s, NULL, false);
    *out = (r->f & F_ROK) ? true : sv_true(r);
    DEC(r);
    return true;
}

static void run_destroy(Obj *o) {
    if (!vm.started || vm.exiting == 2) return;
    CV *d = find_method(o->blessed, "DESTROY");
    if (!d) return;
    // DESTROY runs as if in an eval: errors become warnings
    SV *ref = sv_rv(o);
    AV *args = av_new();
    av_push(args, ref);
    SV *saved_err = sv_copy(errsv);
    jmp_buf jb, *saved = vm.jb;
    size_t sp = vm.sp, nmark = vm.nmark;
    int nframe = vm.nframe;
    vm.jb = &jb;
    eval_push(vm.nframe, CTX_VOID);
    if (!setjmp(jb)) {
        pushmark();
        call_cv(d, args, CTX_VOID, false);
        vm.neval--;
    } else {
        size_t l;
        const char *m = sv_str(errsv, &l);
        char *w = xmalloc(l + 16);
        memcpy(w, "\t(in cleanup) ", 14);
        memcpy(w + 14, m, l);
        print_warning(w, l + 14);
        free(w);
    }
    vm.jb = saved;
    (void)nframe;
    drop_to(sp);
    vm.nmark = nmark;
    sv_set(errsv, saved_err);
    DEC(saved_err);
}

// --- calling -----------------------------------------------------------------

static void call_builtin(int id, Obj **args, int n, int ctx);

// pushes the results of a call made from C. The mark is already pushed;
// the arguments are in args (a new frame owns them).
static void call_cv(CV *cv, AV *args, int ctx, bool share_args) {
    size_t mark = popmark();
    drop_to(mark);
    if (cv->constval) {
        AV *v = (AV *)((SV *)cv->constval)->rv;
        if (ctx == CTX_LIST)
            for (size_t i = 0; i < v->len; i++) PUSH(sv_copy(v->a[v->off + i]));
        else if (ctx == CTX_SCALAR)
            PUSH(v->len ? sv_copy(v->a[v->off + v->len - 1]) : sv_new());
        if (!share_args) DEC(args);
        return;
    }
    if (cv->fn) {
        Obj **a = xmalloc((args->len + 1) * sizeof(Obj *));
        size_t n = args->len;
        for (size_t i = 0; i < n; i++) {
            SV *e = args->a[args->off + i];
            a[i] = e ? inc((Obj *)e) : (Obj *)sv_new();
        }
        size_t base = vm.sp;
        cv->fn(&vm, a, (int)n, ctx);
        for (size_t i = 0; i < n; i++) DEC(a[i]);
        free(a);
        if (!share_args) DEC(args);
        // exactly what the context asks for
        if (ctx == CTX_SCALAR) {
            if (vm.sp == base) PUSH(sv_new());
            else if (vm.sp > base + 1) {
                Obj *last = pop();
                drop_to(base);
                push(last);
            }
        } else if (ctx == CTX_VOID)
            drop_to(base);
        return;
    }
    if (!cv->p) die_fmt("Undefined subroutine &%s called", cv->name ? cv->name : "__ANON__");
    if (share_args) INC(args);
    INC(cv);
    Frame *f = frame_push(cv->p, cv, args, ctx);
    f->stop = true;
    run();
}

static CV *code_of(SV *s, bool *found) {
    if (s && (s->f & F_ROK)) {
        if (s->rv->kind == K_CV) return (CV *)s->rv;
        CV *m = overload_method(s, "&{}");
        if (m) {
            SV *r = call_overload(m, s, NULL, false);
            CV *c = (r->f & F_ROK) && r->rv->kind == K_CV ? (CV *)r->rv : NULL;
            // kept alive by the object, usually
            DEC(r);
            if (c) return c;
        }
        die_fmt("Not a CODE reference");
    }
    if (sv_defined(s)) {
        // a symbolic reference: the name of a sub
        const char *name = sv_str(s, NULL);
        Frame *f = cur_frame();
        GV *g = gv_fetch(f ? f->pkg : "main", name, strlen(name), false);
        if (g && g->cv) return g->cv;
        die_fmt("Undefined subroutine &%s called", strstr(name, "::") ? name : g ? g->name : name);
    }
    if (found) *found = false;
    die_fmt("Can't use an undefined value as a subroutine reference");
    return NULL;
}

// sets up a call made from bytecode: args are on the stack above the mark
static void call_from_stack(CV *cv, int ctx, AV *shared_args) {
    size_t mark = popmark();
    AV *args;
    if (shared_args) {
        drop_to(mark);
        args = shared_args;
        INC(args);
    } else {
        args = av_new();
        size_t n = vm.sp - mark;
        av_reserve(args, n);
        for (size_t i = 0; i < n; i++) {
            Obj *o = vm.stack[mark + i];
            if (o->kind != K_SV) { // an aggregate pushed whole: pass its count
                SV *c = as_sv(o);
                DEC(o);
                o = (Obj *)c;
            }
            args->a[i] = (SV *)o; // the stack's count moves into @_
        }
        args->len = n;
        vm.sp = mark;
    }
    if (cv->constval || cv->fn) {
        pushmark();
        call_cv(cv, args, ctx, false);
        return;
    }
    if (!cv->p) {
        // AUTOLOAD
        const char *pkg = cv->pkg ? cv->pkg : "main";
        CV *al = find_method_in(pkg, "AUTOLOAD", 0);
        if (al) {
            char full[512];
            snprintf(full, sizeof full, "%s::AUTOLOAD", al->pkg ? al->pkg : pkg);
            sv_set_pv(global_sv(full), cv->name ? cv->name : "");
            INC(al);
            frame_push(al->p, al, args, ctx);
            return;
        }
        DEC(args);
        die_fmt("Undefined subroutine &%s called", cv->name ? cv->name : "__ANON__");
    }
    INC(cv);
    frame_push(cv->p, cv, args, ctx);
}

// --- arithmetic --------------------------------------------------------------

static SV *str_increment(SV *s) {
    // "aa" -> "ab", "Az" -> "Ba", "zz" -> "aaa", "a9" -> "b0"
    size_t n = s->len;
    char *b = xmalloc(n + 2);
    memcpy(b, s->pv, n);
    int i = (int)n - 1;
    for (; i >= 0; i--) {
        char c = b[i];
        if (c == 'z') b[i] = 'a';
        else if (c == 'Z') b[i] = 'A';
        else if (c == '9') b[i] = '0';
        else {
            b[i] = c + 1;
            break;
        }
    }
    if (i < 0) {
        char first = s->pv[0];
        memmove(b + 1, b, n);
        b[0] = first >= 'a' && first <= 'z' ? 'a' : first >= 'A' && first <= 'Z' ? 'A' : '1';
        n++;
    }
    SV *r = sv_pvn(b, n);
    free(b);
    return r;
}

static bool magic_incr_ok(SV *s) {
    if (!(s->f & F_POK) || (s->f & F_NUMSTR) || s->len == 0) return false;
    size_t i = 0;
    while (i < s->len && isalpha((unsigned char)s->pv[i])) i++;
    while (i < s->len && isdigit((unsigned char)s->pv[i])) i++;
    return i == s->len && !looks_like_number(s);
}

static int sv_cmp_str(SV *a, SV *b) {
    size_t la, lb;
    const char *pa = sv_str(a, &la);
    char *ca = NULL;
    if (b && (b->f & F_ROK)) { // sv_str's buffer for references is a small ring
        ca = xstrndup(pa, la);
        pa = ca;
    }
    const char *pb = sv_str(b, &lb);
    int c = memcmp(pa, pb, la < lb ? la : lb);
    free(ca);
    if (c) return c < 0 ? -1 : 1;
    return la < lb ? -1 : la > lb ? 1 : 0;
}

static const char *ov_name(int op) {
    switch (op) {
    case OPB_ADD: return "+";
    case OPB_SUB: return "-";
    case OPB_MUL: return "*";
    case OPB_DIV: return "/";
    case OPB_MOD: return "%";
    case OPB_POW: return "**";
    case OPB_CONCAT: return ".";
    case OPB_REPEAT: return "x";
    case OPB_NUM_EQ: return "==";
    case OPB_NUM_NE: return "!=";
    case OPB_NUM_LT: return "<";
    case OPB_NUM_GT: return ">";
    case OPB_NUM_LE: return "<=";
    case OPB_NUM_GE: return ">=";
    case OPB_NCMP: return "<=>";
    case OPB_STR_EQ: return "eq";
    case OPB_STR_NE: return "ne";
    case OPB_STR_LT: return "lt";
    case OPB_STR_GT: return "gt";
    case OPB_STR_LE: return "le";
    case OPB_STR_GE: return "ge";
    case OPB_SCMP: return "cmp";
    }
    return NULL;
}

static SV *bool_sv(bool b) { return (SV *)inc((Obj *)(b ? sv_yes : sv_no)); }

static SV *binop(int op, SV *a, SV *b);

static SV *try_overload(int op, SV *a, SV *b, bool *done) {
    const char *name = ov_name(op);
    *done = false;
    if (!name) return NULL;
    CV *m = NULL;
    bool swapped = false;
    if (has_overload(a)) m = overload_method(a, name);
    if (!m && has_overload(b)) {
        m = overload_method(b, name);
        swapped = m != NULL;
    }
    if (m) {
        *done = true;
        return swapped ? call_overload(m, b, a, true) : call_overload(m, a, b, false);
    }
    // fallbacks through <=> and cmp
    const char *cmpname = NULL;
    if (op >= OPB_NUM_EQ && op <= OPB_NUM_GE) cmpname = "<=>";
    if (op >= OPB_STR_EQ && op <= OPB_STR_GE) cmpname = "cmp";
    if (op == OPB_ADD + 100) cmpname = NULL;
    if (cmpname) {
        if (has_overload(a)) m = overload_method(a, cmpname);
        if (!m && has_overload(b)) {
            m = overload_method(b, cmpname);
            swapped = m != NULL;
        }
        if (m) {
            *done = true;
            SV *r = swapped ? call_overload(m, b, a, true) : call_overload(m, a, b, false);
            int64_t c = sv_ivval(r);
            DEC(r);
            switch (op) {
            case OPB_NUM_EQ: case OPB_STR_EQ: return bool_sv(c == 0);
            case OPB_NUM_NE: case OPB_STR_NE: return bool_sv(c != 0);
            case OPB_NUM_LT: case OPB_STR_LT: return bool_sv(c < 0);
            case OPB_NUM_GT: case OPB_STR_GT: return bool_sv(c > 0);
            case OPB_NUM_LE: case OPB_STR_LE: return bool_sv(c <= 0);
            case OPB_NUM_GE: case OPB_STR_GE: return bool_sv(c >= 0);
            }
        }
    }
    // - from +, etc.: use the string or number conversion (the default)
    return NULL;
}

static SV *binop(int op, SV *a, SV *b) {
    if (any_overload && (((a->f & F_ROK) && a->rv->blessed) || ((b->f & F_ROK) && b->rv->blessed))) {
        bool done;
        SV *r = try_overload(op, a, b, &done);
        if (done) return r;
    }
    int64_t ia, ib;
    double na, nb;
    bool inta, intb;
    switch (op) {
    case OPB_ADD: case OPB_SUB: case OPB_MUL: {
        inta = sv_numval(a, &ia, &na);
        intb = sv_numval(b, &ib, &nb);
        if (inta && intb) {
            int64_t r;
            bool ovf = op == OPB_ADD ? __builtin_add_overflow(ia, ib, &r)
                     : op == OPB_SUB ? __builtin_sub_overflow(ia, ib, &r)
                                     : __builtin_mul_overflow(ia, ib, &r);
            if (!ovf) return sv_iv(r);
            na = (double)ia;
            nb = (double)ib;
        } else {
            if (inta) na = (double)ia;
            if (intb) nb = (double)ib;
        }
        double r = op == OPB_ADD ? na + nb : op == OPB_SUB ? na - nb : na * nb;
        return sv_nv(r);
    }
    case OPB_DIV: {
        double x = sv_nvval(a), y = sv_nvval(b);
        if (y == 0) die_fmt("Illegal division by zero");
        double r = x / y;
        if (r == floor(r) && fabs(r) < 9e15) return sv_iv((int64_t)r);
        return sv_nv(r);
    }
    case OPB_MOD: {
        inta = sv_numval(a, &ia, &na);
        intb = sv_numval(b, &ib, &nb);
        if (!inta) ia = isinf(na) || isnan(na) ? 0 : (int64_t)na;
        if (!intb) ib = isinf(nb) || isnan(nb) ? 0 : (int64_t)nb;
        if (ib == 0) die_fmt("Illegal modulus zero");
        int64_t r = ia % ib;
        if (r != 0 && ((r < 0) != (ib < 0))) r += ib;
        return sv_iv(r);
    }
    case OPB_POW: {
        inta = sv_numval(a, &ia, &na);
        intb = sv_numval(b, &ib, &nb);
        uint64_t ua = ia < 0 ? -(uint64_t)ia : (uint64_t)ia;
        if (inta && intb && ib >= 0 && (ua & (ua - 1))) { // powers of 2 give a float, as in perl
            int64_t r = 1, base = ia;
            bool ovf = false;
            for (int64_t e = ib; e > 0; e >>= 1) {
                if (e & 1) ovf |= __builtin_mul_overflow(r, base, &r);
                if (e > 1) ovf |= __builtin_mul_overflow(base, base, &base);
                if (ovf) break;
            }
            if (!ovf) return sv_iv(r);
        }
        return sv_nv(pow(inta ? (double)ia : na, intb ? (double)ib : nb));
    }
    case OPB_CONCAT: {
        size_t la, lb;
        const char *pa = sv_str(a, &la);
        SV *r = sv_new();
        sv_set_pvn(r, pa, la);
        const char *pb = sv_str(b, &lb);
        sv_cat(r, pb, lb);
        return r;
    }
    case OPB_REPEAT: {
        int64_t n = sv_ivval(b);
        size_t l;
        const char *p = sv_str(a, &l);
        SV *r = sv_new();
        if (n <= 0 || l == 0) {
            sv_set_pvn(r, "", 0);
            return r;
        }
        char *tmp = xstrndup(p, l);
        sv_grow(r, l * n);
        for (int64_t i = 0; i < n; i++) memcpy(r->pv + i * l, tmp, l);
        free(tmp);
        r->len = l * n;
        r->pv[r->len] = 0;
        r->f = F_POK;
        return r;
    }
    case OPB_NUM_EQ: case OPB_NUM_NE: case OPB_NUM_LT: case OPB_NUM_GT: case OPB_NUM_LE: case OPB_NUM_GE:
    case OPB_NCMP: {
        inta = sv_numval(a, &ia, &na);
        intb = sv_numval(b, &ib, &nb);
        int c;
        if (inta && intb)
            c = ia < ib ? -1 : ia > ib ? 1 : 0;
        else {
            double x = inta ? (double)ia : na, y = intb ? (double)ib : nb;
            if (isnan(x) || isnan(y)) {
                if (op == OPB_NCMP) return sv_new();
                return bool_sv(op == OPB_NUM_NE);
            }
            c = x < y ? -1 : x > y ? 1 : 0;
        }
        switch (op) {
        case OPB_NUM_EQ: return bool_sv(c == 0);
        case OPB_NUM_NE: return bool_sv(c != 0);
        case OPB_NUM_LT: return bool_sv(c < 0);
        case OPB_NUM_GT: return bool_sv(c > 0);
        case OPB_NUM_LE: return bool_sv(c <= 0);
        case OPB_NUM_GE: return bool_sv(c >= 0);
        default: return sv_iv(c);
        }
    }
    case OPB_STR_EQ: case OPB_STR_NE: case OPB_STR_LT: case OPB_STR_GT: case OPB_STR_LE: case OPB_STR_GE:
    case OPB_SCMP: {
        int c = sv_cmp_str(a, b);
        switch (op) {
        case OPB_STR_EQ: return bool_sv(c == 0);
        case OPB_STR_NE: return bool_sv(c != 0);
        case OPB_STR_LT: return bool_sv(c < 0);
        case OPB_STR_GT: return bool_sv(c > 0);
        case OPB_STR_LE: return bool_sv(c <= 0);
        case OPB_STR_GE: return bool_sv(c >= 0);
        default: return sv_iv(c);
        }
    }
    case OPB_BAND: case OPB_BOR: case OPB_BXOR: {
        // strings on both sides: bitwise on the bytes
        if ((a->f & F_POK) && !(a->f & F_NUMSTR) && (b->f & F_POK) && !(b->f & F_NUMSTR) && !looks_like_number(a) && !looks_like_number(b)) {
            size_t la = a->len, lb = b->len, n = op == OPB_BAND ? (la < lb ? la : lb) : (la > lb ? la : lb);
            char *r = xmalloc(n + 1);
            for (size_t i = 0; i < n; i++) {
                unsigned char x = i < la ? a->pv[i] : 0, y = i < lb ? b->pv[i] : 0;
                r[i] = op == OPB_BAND ? x & y : op == OPB_BOR ? x | y : x ^ y;
            }
            SV *s = sv_pvn(r, n);
            free(r);
            return s;
        }
        uint64_t x = (uint64_t)sv_ivval(a), y = (uint64_t)sv_ivval(b);
        uint64_t r = op == OPB_BAND ? x & y : op == OPB_BOR ? x | y : x ^ y;
        if (r > (uint64_t)INT64_MAX) return sv_nv((double)r);
        return sv_iv((int64_t)r);
    }
    case OPB_SHL: {
        int64_t s = sv_ivval(b);
        uint64_t x = (uint64_t)sv_ivval(a);
        uint64_t r = s >= 64 ? 0 : x << s;
        if (r > (uint64_t)INT64_MAX) return sv_nv((double)r);
        return sv_iv((int64_t)r);
    }
    case OPB_SHR: {
        int64_t s = sv_ivval(b);
        uint64_t x = (uint64_t)sv_ivval(a);
        return sv_iv(s >= 64 ? 0 : (int64_t)(x >> s));
    }
    case OPB_XOR: return bool_sv(sv_true(a) != sv_true(b));
    }
    die_fmt("internal error: binary operator %d", op);
    return NULL;
}

// --- regex glue (builtins.c) -------------------------------------------------

static void op_match(Frame *f, int ri, int flags, int patconst);
static void op_subst_init(Frame *f, int slot, int ri, int flags, int *pc, int done);
static bool op_subst_next(Frame *f, int slot);
static void op_trans(Frame *f, TransTable *t, int squeeze);
static void op_matchvar(int n);
static void op_split(Frame *f, int ri, int mode, int ctx);
static void op_print(int kind);
static void op_sort(Frame *f, int flags, int ctx);
static void op_readline(int ctx);
static void op_filetest(int op);
static void op_backtick(int ctx);
static void op_eval_str(Frame *f, int ctx, EvalScope *sc);
static SV *make_qr(Regex *re, const char *flags);
static SV *fh_ref(GV *g);
static AV *deref_av(SV *r, bool lv, const char *pkg);
static HV *deref_hv(SV *r, bool lv, const char *pkg);
static void glob_assign(SV *val, const char *name, const char *pkg);

// --- the main loop -----------------------------------------------------------

static SV *pad_sv(Frame *f, int slot) {
    Obj *o = f->pad[slot];
    if (!o) {
        char k = f->p->padkind ? f->p->padkind[slot] : '$';
        o = k == '@' ? (Obj *)av_new() : k == '%' ? (Obj *)hv_new() : (Obj *)sv_new();
        f->pad[slot] = o;
    }
    return (SV *)o;
}

static void iter_set(Frame *f, int slot, Obj *o) {
    Obj *old = f->pad[slot];
    f->pad[slot] = o;
    DEC(old);
}

static SV *iter_next(Iter *it, bool *done) {
    if (it->range) {
        if (it->from + (int64_t)it->i > it->to) {
            *done = true;
            return NULL;
        }
        *done = false;
        return sv_iv(it->from + (int64_t)it->i++);
    }
    if (it->i >= it->list->len) {
        *done = true;
        return NULL;
    }
    *done = false;
    SV **p = &it->list->a[it->list->off + it->i++];
    if (!*p) *p = sv_new();
    return (SV *)inc((Obj *)*p);
}

static void sv_inc_dec(SV *c, int d) {
    sv_ro_check(c);
    if (d > 0 && magic_incr_ok(c)) {
        SV *r = str_increment(c);
        sv_set(c, r);
        DEC(r);
        return;
    }
    if (!sv_defined(c)) {
        sv_set_iv(c, d);
        return;
    }
    if ((c->f & F_ROK) && has_overload(c)) {
        SV *one = sv_iv(1);
        SV *r = binop(d > 0 ? OPB_ADD : OPB_SUB, c, one);
        DEC(one);
        sv_set(c, r);
        DEC(r);
        return;
    }
    int64_t iv;
    double nv;
    if (sv_numval(c, &iv, &nv)) {
        int64_t r;
        if (!__builtin_add_overflow(iv, (int64_t)d, &r)) {
            sv_set_iv(c, r);
            return;
        }
        nv = (double)iv;
    }
    sv_set_nv(c, nv + d);
}

static SV *container_of(Obj *o, const char *what) {
    if (o->kind != K_SV) die_fmt("Can't modify %s in %s", o->kind == K_AV ? "array" : "hash", what);
    return (SV *)o;
}

static void run(void) {
    jmp_buf jb;
    jmp_buf *saved_jb = vm.jb;
    int stop_depth = vm.nframe; // the frame we were called for
    vm.jb = &jb;
    if (setjmp(jb)) {
        vm.jb = &jb; // resumed after die: an eval in this loop caught it
    }
    Frame *f = cur_frame();
    int32_t *code = f->p->code;
    int pc = f->pc;
#define RELOAD()                     \
    do {                             \
        f = cur_frame();             \
        code = f->p->code;           \
        pc = f->pc;                  \
    } while (0)
    for (;;) {
        vm.cur_pc = pc;
        int op = code[pc++];
        switch (op) {
        case OP_NOP:
            pc++; // a placeholder with one operand
            break;
        case OP_CONST:
            PUSHINC(f->p->consts[code[pc++]]);
            break;
        case OP_UNDEF:
            PUSH(sv_new());
            break;
        case OP_POP:
            DEC(pop());
            break;
        case OP_DUP:
            PUSHINC(top());
            break;
        case OP_SWAP: {
            Obj *a = vm.stack[vm.sp - 1];
            vm.stack[vm.sp - 1] = vm.stack[vm.sp - 2];
            vm.stack[vm.sp - 2] = a;
            break;
        }
        case OP_PUSHMARK:
            pushmark();
            break;
        case OP_PAD: {
            int s = code[pc++];
            Obj *o = f->pad[s];
            if (!o) o = (Obj *)pad_sv(f, s);
            PUSHINC(o);
            break;
        }
        case OP_CAP:
            PUSHINC(f->cv->caps[code[pc++]]);
            break;
        case OP_GVSV:
            PUSHINC(gv_sv(f->p->ptrs[code[pc++]]));
            break;
        case OP_GVAV:
            PUSHINC(gv_av(f->p->ptrs[code[pc++]]));
            break;
        case OP_GVHV:
            PUSHINC(gv_hv(f->p->ptrs[code[pc++]]));
            break;
        case OP_ARGS:
            if (!f->args) f->args = av_new();
            PUSHINC(f->args);
            break;
        case OP_PADFREE: {
            int s = code[pc++];
            Obj *o = f->pad[s];
            if (o) {
                if (o->rc > 1) {
                    DEC(o);
                    f->pad[s] = NULL;
                } else if (o->kind == K_SV) {
                    if (((SV *)o)->f & F_ROK) sv_clear((SV *)o);
                } else if (o->kind == K_AV)
                    av_clear((AV *)o);
                else if (o->kind == K_HV)
                    hv_clear((HV *)o);
            }
            break;
        }
        case OP_INTRO: {
            int s = code[pc++];
            Obj *o = f->pad[s];
            char k = f->p->padkind[s];
            if (f->intro[s] && o && o->rc > 1) {
                // a closure or a reference still holds the old one: make a new one
                DEC(o);
                o = k == '$' ? (Obj *)sv_new() : k == '@' ? (Obj *)av_new() : (Obj *)hv_new();
                f->pad[s] = o;
            } else if (o) {
                if (k == '$') {
                    SV *sv = (SV *)o;
                    sv->f &= ~F_RO;
                    sv_clear(sv);
                    sv->pos = -1;
                } else if (k == '@')
                    av_clear((AV *)o);
                else
                    hv_clear((HV *)o);
                if (o->blessed) o->blessed = NULL;
            } else
                f->pad[s] = k == '$' ? (Obj *)sv_new() : k == '@' ? (Obj *)av_new() : (Obj *)hv_new();
            f->intro[s] = 1;
            break;
        }
        case OP_STATIC: {
            Proto *p = f->p->ptrs[code[pc++]];
            PUSHINC(p->statics[code[pc++]]);
            break;
        }
        case OP_STATIC_ONCE: {
            Proto *p = f->p->ptrs[code[pc]];
            int idx = code[pc + 1], target = code[pc + 2];
            pc += 3;
            if (p->static_init[idx]) pc = target;
            else p->static_init[idx] = 1;
            break;
        }
        case OP_SASSIGN: case OP_SASSIGN2: {
            int keep = code[pc++];
            Obj *c, *v;
            if (op == OP_SASSIGN) {
                c = pop();
                v = pop();
            } else {
                v = pop();
                c = pop();
            }
            SV *val = as_sv(v);
            if (c->kind == K_AV || c->kind == K_HV) {
                // @a = $x is a list assignment of one value
                if (c->kind == K_AV) {
                    av_clear((AV *)c);
                    av_push((AV *)c, sv_copy(val));
                } else
                    die_fmt("Odd number of elements in hash assignment");
            } else
                sv_set((SV *)c, val);
            if ((Obj *)val != v) DEC(val);
            DEC(v);
            if (keep) push(c);
            else DEC(c);
            break;
        }
        case OP_AASSIGN: {
            int ctx = code[pc++];
            size_t m2 = popmark(), m1 = popmark();
            size_t nr = m2 - m1, nl = vm.sp - m2;
            // copy the right side first: the two sides may share variables
            SV **vals = xmalloc((nr + 1) * sizeof(SV *));
            for (size_t i = 0; i < nr; i++) {
                Obj *o = vm.stack[m1 + i];
                vals[i] = o->kind == K_SV ? sv_copy((SV *)o) : as_sv(o);
            }
            size_t vi = 0;
            for (size_t i = 0; i < nl; i++) {
                Obj *o = vm.stack[m2 + i];
                if (o->kind == K_SV) {
                    SV *t = (SV *)o;
                    if (vi < nr) {
                        sv_set(t, vals[vi]);
                        DEC(vals[vi]);
                        vals[vi++] = NULL;
                    } else
                        sv_set_undef(t);
                } else if (o->kind == K_AV) {
                    AV *a = (AV *)o;
                    av_clear(a);
                    av_reserve(a, nr - vi);
                    while (vi < nr) {
                        av_push(a, vals[vi]);
                        vals[vi++] = NULL;
                    }
                } else if (o->kind == K_HV) {
                    HV *h = (HV *)o;
                    hv_clear(h);
                    if ((nr - vi) % 2 == 1) warn_fmt("Odd number of elements in hash assignment");
                    while (vi < nr) {
                        size_t kl;
                        const char *k = sv_str(vals[vi], &kl);
                        SV *v = vi + 1 < nr ? vals[vi + 1] : sv_new();
                        hv_store(h, k, kl, v);
                        DEC(vals[vi]);
                        vals[vi] = NULL;
                        if (vi + 1 < nr) vals[vi + 1] = NULL;
                        vi += 2;
                    }
                }
            }
            for (size_t i = 0; i < nr; i++) DEC(vals[i]);
            free(vals);
            if (ctx == CTX_LIST) {
                // the left side's values
                Obj **l = xmalloc((nl + 1) * sizeof(Obj *));
                for (size_t i = 0; i < nl; i++) l[i] = inc(vm.stack[m2 + i]);
                drop_to(m1);
                for (size_t i = 0; i < nl; i++) {
                    if (l[i]->kind == K_SV) push(l[i]);
                    else if (l[i]->kind == K_AV) {
                        AV *a = (AV *)l[i];
                        for (size_t j = 0; j < a->len; j++) PUSHINC(av_fetch_lv(a, j));
                        DEC(a);
                    } else {
                        HV *h = (HV *)l[i];
                        for (size_t j = 0; j < h->ne; j++)
                            if (h->e[j].v) {
                                PUSH(sv_pvn(h->e[j].k, h->e[j].klen));
                                PUSHINC(h->e[j].v);
                            }
                        DEC(h);
                    }
                }
                free(l);
            } else {
                drop_to(m1);
                if (ctx == CTX_SCALAR) PUSH(sv_iv(nr));
            }
            break;
        }
        case OP_AV_FLATTEN: {
            AV *a = (AV *)pop();
            if (a->kind != K_AV) {
                push((Obj *)a);
                break;
            }
            size_t n = a->len;
            for (size_t i = 0; i < n; i++) PUSHINC(av_fetch_lv(a, i));
            DEC(a);
            break;
        }
        case OP_HV_FLATTEN: {
            HV *h = (HV *)pop();
            if (h->kind != K_HV) {
                push((Obj *)h);
                break;
            }
            for (size_t i = 0; i < h->ne; i++)
                if (h->e[i].v) {
                    PUSH(sv_pvn(h->e[i].k, h->e[i].klen));
                    PUSHINC(h->e[i].v);
                }
            DEC(h);
            break;
        }
        case OP_AV_COUNT: {
            Obj *o = pop();
            PUSH(sv_iv(o->kind == K_AV ? (int64_t)((AV *)o)->len : o->kind == K_HV ? (int64_t)((HV *)o)->n : 1));
            DEC(o);
            break;
        }
        case OP_HV_COUNT: {
            Obj *o = pop();
            PUSH(sv_iv(o->kind == K_HV ? (int64_t)((HV *)o)->n : o->kind == K_AV ? (int64_t)((AV *)o)->len : 1));
            DEC(o);
            break;
        }
        case OP_AV_LAST: {
            AV *a = (AV *)pop();
            PUSH(sv_iv((int64_t)a->len - 1));
            DEC(a);
            break;
        }
        case OP_SET_AV_LAST: {
            AV *a = (AV *)pop();
            SV *v = pops();
            int64_t n = sv_ivval(v) + 1;
            av_fill(a, n < 0 ? 0 : (size_t)n);
            PUSH(v);
            DEC(a);
            break;
        }
        case OP_AELEM: {
            int lv = code[pc++];
            SV *idx = pops();
            AV *a = (AV *)pop();
            if (a->kind != K_AV) die_fmt("Not an ARRAY reference");
            int64_t i = sv_ivval(idx);
            DEC(idx);
            if (lv) PUSHINC(av_fetch_lv(a, i));
            else {
                SV *e = av_fetch(a, i);
                PUSH(e ? inc((Obj *)e) : (Obj *)sv_new());
            }
            DEC(a);
            break;
        }
        case OP_HELEM: {
            int lv = code[pc++];
            SV *key = pops();
            HV *h = (HV *)pop();
            if (h->kind != K_HV) die_fmt("Not a HASH reference");
            size_t kl;
            const char *k = sv_str(key, &kl);
            if (lv) PUSHINC(hv_fetch_lv(h, k, kl));
            else {
                SV *e = hv_fetch(h, k, kl);
                PUSH(e ? inc((Obj *)e) : (Obj *)sv_new());
            }
            DEC(key);
            DEC(h);
            break;
        }
        case OP_ASLICE: case OP_HSLICE: case OP_KVSLICE: {
            int arg = code[pc++];
            int ctx = arg & 15, lv = arg >> 4;
            Obj *agg = pop();
            size_t m = popmark();
            size_t n = vm.sp - m;
            Obj **out = xmalloc((n * 2 + 1) * sizeof(Obj *));
            size_t no = 0;
            for (size_t i = 0; i < n; i++) {
                SV *k = (SV *)vm.stack[m + i];
                if (op == OP_ASLICE) {
                    if (agg->kind != K_AV) die_fmt("Not an ARRAY reference");
                    int64_t ix = sv_ivval(k);
                    SV *e = lv ? av_fetch_lv((AV *)agg, ix) : av_fetch((AV *)agg, ix);
                    out[no++] = e ? inc((Obj *)e) : (Obj *)sv_new();
                } else {
                    if (agg->kind != K_HV) die_fmt("Not a HASH reference");
                    size_t kl;
                    const char *ks = sv_str(k, &kl);
                    SV *e = lv ? hv_fetch_lv((HV *)agg, ks, kl) : hv_fetch((HV *)agg, ks, kl);
                    if (op == OP_KVSLICE) {
                        if (!e) continue;
                        out[no++] = (Obj *)sv_pvn(ks, kl);
                    }
                    out[no++] = e ? inc((Obj *)e) : (Obj *)sv_new();
                }
            }
            drop_to(m);
            DEC(agg);
            if (ctx == CTX_LIST)
                for (size_t i = 0; i < no; i++) push(out[i]);
            else {
                for (size_t i = 0; i + 1 < no; i++) DEC(out[i]);
                if (no) push(out[no - 1]);
                else PUSH(sv_new());
            }
            free(out);
            break;
        }
        case OP_LSLICE: {
            int ctx = code[pc++];
            size_t m2 = popmark(), m1 = popmark();
            size_t nl = m2 - m1, ni = vm.sp - m2;
            Obj **out = xmalloc((ni + 1) * sizeof(Obj *));
            for (size_t i = 0; i < ni; i++) {
                int64_t ix = sv_ivval((SV *)vm.stack[m2 + i]);
                if (ix < 0) ix += nl;
                out[i] = ix >= 0 && (size_t)ix < nl ? inc(vm.stack[m1 + ix]) : (Obj *)sv_new();
            }
            drop_to(m1);
            if (ctx == CTX_LIST)
                for (size_t i = 0; i < ni; i++) push(out[i]);
            else {
                for (size_t i = 0; i + 1 < ni; i++) DEC(out[i]);
                if (ni) push(out[ni - 1]);
                else PUSH(sv_new());
            }
            free(out);
            break;
        }
        case OP_RV2SV: {
            int lv = code[pc++];
            SV *r = pops();
            if ((r->f & F_ROK) && r->rv->kind == K_SV) {
                PUSHINC(r->rv);
            } else if (!sv_defined(r) && lv) {
                SV *n = sv_new();
                sv_set_rv(r, (Obj *)n);
                DEC(n);
                PUSHINC(n);
            } else if ((r->f & F_ROK)) {
                CV *m = overload_method(r, "${}");
                if (m) {
                    SV *x = call_overload(m, r, NULL, false);
                    PUSHINC(((SV *)x)->rv);
                    DEC(x);
                } else
                    die_fmt("Not a SCALAR reference");
            } else if (sv_defined(r)) {
                const char *name = sv_str(r, NULL);
                PUSHINC(gv_sv(gv_fetch(f->pkg, name, strlen(name), true)));
            } else
                die_fmt("Can't use an undefined value as a SCALAR reference");
            DEC(r);
            break;
        }
        case OP_RV2AV: {
            int lv = code[pc++];
            SV *r = pops();
            if (r->kind != K_SV) { // already an aggregate
                push((Obj *)r);
                break;
            }
            if (lv == 2 && (r->f & F_ROK) && r->rv->kind == K_AV) {
                PUSHINC(r->rv);
                DEC(r);
                break;
            }
            Obj *o = lv == 2 ? (Obj *)deref_hv(r, false, f->pkg) : (Obj *)deref_av(r, lv, f->pkg);
            push(o);
            DEC(r);
            break;
        }
        case OP_RV2HV: {
            int lv = code[pc++];
            SV *r = pops();
            if (r->kind != K_SV) {
                push((Obj *)r);
                break;
            }
            if (lv == 2 && (r->f & F_ROK) && r->rv->kind == K_AV) {
                PUSHINC(r->rv);
                DEC(r);
                break;
            }
            push((Obj *)deref_hv(r, lv == 1, f->pkg));
            DEC(r);
            break;
        }
        case OP_REFGEN: {
            Obj *o = pop();
            if (o->kind == K_SV && ((SV *)o)->f & F_ROK && ((SV *)o)->rv->kind == K_IO && o->rc == 1) {
                push(o); // \*FH: already a handle reference
                break;
            }
            PUSH(sv_rv(o));
            DEC(o);
            break;
        }
        case OP_REFGEN_LIST: {
            size_t m = popmark();
            for (size_t i = m; i < vm.sp; i++) {
                Obj *o = vm.stack[i];
                vm.stack[i] = (Obj *)sv_rv(o);
                DEC(o);
            }
            break;
        }
        case OP_SCALAR_LAST: {
            size_t m = popmark();
            if (vm.sp == m) PUSH(sv_new());
            else {
                Obj *last = pop();
                drop_to(m);
                push(last);
            }
            break;
        }
        case OP_ANONLIST: {
            size_t m = popmark();
            AV *a = av_new();
            size_t n = vm.sp - m;
            av_reserve(a, n);
            for (size_t i = 0; i < n; i++) {
                Obj *o = vm.stack[m + i];
                av_push(a, o->kind == K_SV ? sv_copy((SV *)o) : as_sv(o));
            }
            drop_to(m);
            PUSH(sv_rv_noinc((Obj *)a));
            break;
        }
        case OP_ANONHASH: {
            size_t m = popmark();
            HV *h = hv_new();
            size_t n = vm.sp - m;
            for (size_t i = 0; i < n; i += 2) {
                size_t kl;
                const char *k = sv_str((SV *)vm.stack[m + i], &kl);
                SV *v = i + 1 < n ? sv_copy((SV *)vm.stack[m + i + 1]) : sv_new();
                hv_store(h, k, kl, v);
            }
            drop_to(m);
            PUSH(sv_rv_noinc((Obj *)h));
            break;
        }
        case OP_ANONSUB: {
            Proto *p = f->p->ptrs[code[pc++]];
            CV *cv = make_closure(p, f);
            PUSH(sv_rv_noinc((Obj *)cv));
            break;
        }
        case OP_FUNCREF: {
            GV *g = f->p->ptrs[code[pc++]];
            if (!g->cv) {
                g->cv = cv_new(); // a stub, filled in when the sub is defined
                g->cv->name = g->name;
                g->cv->pkg = g->pkg;
            }
            PUSH(sv_rv((Obj *)g->cv));
            break;
        }
        case OP_BIN: {
            int bop = code[pc++];
            SV *b = as_sv(pop()), *a = as_sv(pop());
            SV *r = binop(bop, a, b);
            DEC(a);
            DEC(b);
            PUSH(r);
            break;
        }
        case OP_NEG: {
            SV *a = as_sv(pop());
            SV *r;
            CV *m = (a->f & F_ROK) ? overload_method(a, "neg") : NULL;
            if (m)
                r = call_overload(m, a, NULL, false);
            else if ((a->f & F_POK) && !(a->f & F_NUMSTR) && a->len && !looks_like_number(a)) {
                if (a->pv[0] == '-') {
                    r = sv_pvn(a->pv + 1, a->len - 1);
                    r->pv[0] = r->pv[0]; // -"-foo" is "+foo"
                    SV *t = sv_pv("+");
                    sv_cat(t, a->pv + 1, a->len - 1);
                    DEC(r);
                    r = t;
                } else if (a->pv[0] == '+') {
                    r = sv_pv("-");
                    sv_cat(r, a->pv + 1, a->len - 1);
                } else if (isalpha((unsigned char)a->pv[0]) || a->pv[0] == '_') {
                    r = sv_pv("-");
                    sv_cat(r, a->pv, a->len);
                } else
                    r = sv_num(-sv_nvval(a));
            } else {
                int64_t iv;
                double nv;
                if (sv_numval(a, &iv, &nv) && iv != INT64_MIN) r = sv_iv(-iv);
                else r = sv_nv(-(sv_numval(a, &iv, &nv) ? (double)iv : nv));
            }
            DEC(a);
            PUSH(r);
            break;
        }
        case OP_NOT: {
            SV *a = as_sv(pop());
            CV *m = (a->f & F_ROK) ? overload_method(a, "!") : NULL;
            SV *r;
            if (m) r = call_overload(m, a, NULL, false);
            else r = bool_sv(!sv_true(a));
            DEC(a);
            PUSH(r);
            break;
        }
        case OP_BITNOT: {
            SV *a = as_sv(pop());
            uint64_t v = ~(uint64_t)sv_ivval(a);
            DEC(a);
            PUSH(v > (uint64_t)INT64_MAX ? sv_nv((double)v) : sv_iv((int64_t)v));
            break;
        }
        case OP_PREINC: case OP_PREDEC: {
            SV *c = container_of(top(), "increment");
            sv_inc_dec(c, op == OP_PREINC ? 1 : -1);
            break;
        }
        case OP_POSTINC: case OP_POSTDEC: {
            SV *c = container_of(pop(), "increment");
            SV *old = sv_defined(c) ? sv_copy(c) : sv_iv(0);
            sv_inc_dec(c, op == OP_POSTINC ? 1 : -1);
            DEC(c);
            PUSH(old);
            break;
        }
        case OP_ASSIGNOP: {
            int bop = code[pc++];
            SV *v = as_sv(pop());
            SV *c = container_of(top(), "assignment");
            if (bop == OPB_CONCAT && !((c->f | v->f) & F_ROK)) {
                size_t l;
                const char *p = sv_str(v, &l);
                if (!sv_defined(c)) sv_set_pvn(c, "", 0);
                sv_cat(c, p, l);
            } else {
                SV *r = binop(bop, c, v);
                sv_set(c, r);
                DEC(r);
            }
            DEC(v);
            break;
        }
        case OP_JMP:
            pc = code[pc];
            break;
        case OP_JMPF: case OP_JMPT: {
            SV *v = as_sv(pop());
            bool t = sv_true(v);
            DEC(v);
            if (t == (op == OP_JMPT)) pc = code[pc];
            else pc++;
            break;
        }
        case OP_AND: case OP_OR: case OP_DOR: {
            Obj *o = top();
            SV *v = o->kind == K_SV ? (SV *)o : NULL;
            bool jump;
            if (op == OP_DOR) jump = v ? sv_defined(v) : true;
            else {
                bool t = v ? sv_true(v) : (o->kind == K_AV ? ((AV *)o)->len > 0 : ((HV *)o)->n > 0);
                jump = op == OP_AND ? !t : t;
            }
            if (jump) {
                if (v && v->rc > 1 && !(v->f & F_RO) && 0) {
                }
                pc = code[pc];
            } else {
                DEC(pop());
                pc++;
            }
            break;
        }
        case OP_JMP_IF_LIST:
            if (f->ctx == CTX_LIST) pc = code[pc];
            else pc++;
            break;
        case OP_CONCAT_N: {
            int n = code[pc++];
            SV *r = sv_new();
            sv_set_pvn(r, "", 0);
            for (int i = 0; i < n; i++) {
                SV *p = as_sv(vm.stack[vm.sp - n + i]);
                sv_cat_sv(r, p);
                if ((Obj *)p != vm.stack[vm.sp - n + i]) DEC(p);
            }
            drop_to(vm.sp - n);
            PUSH(r);
            break;
        }
        case OP_JOIN_LIST: {
            size_t m = popmark();
            SV *sep = gv_fetchs("main::\"")->sv;
            size_t sl = 1;
            const char *sp = " ";
            if (sep) sp = sv_str(sep, &sl);
            char *sepc = xstrndup(sp, sl);
            SV *r = sv_new();
            sv_set_pvn(r, "", 0);
            for (size_t i = m; i < vm.sp; i++) {
                if (i > m) sv_cat(r, sepc, sl);
                sv_cat_sv(r, as_sv(vm.stack[i]));
            }
            free(sepc);
            drop_to(m);
            PUSH(r);
            break;
        }
        case OP_CALL: {
            GV *g = f->p->ptrs[code[pc]];
            int ctx = code[pc + 1];
            pc += 2;
            CV *cv = g->cv;
            if (!cv) {
                // AUTOLOAD in the sub's package
                CV *al = find_method_in(g->pkg, "AUTOLOAD", 0);
                if (!al) die_fmt("Undefined subroutine &%s called", g->name);
                char full[512];
                snprintf(full, sizeof full, "%s::AUTOLOAD", al->pkg ? al->pkg : g->pkg);
                sv_set_pv(global_sv(full), g->name);
                cv = al;
            }
            f->pc = pc;
            int depth = vm.nframe;
            call_from_stack(cv, ctx, NULL);
            if (vm.nframe != depth) RELOAD();
            break;
        }
        case OP_CALL_SV: {
            int ctx = code[pc], share = code[pc + 1];
            pc += 2;
            SV *c = pops();
            CV *cv = code_of(c, NULL);
            INC(cv);
            DEC(c);
            f->pc = pc;
            int depth = vm.nframe;
            call_from_stack(cv, ctx, share ? (f->args ? f->args : (f->args = av_new())) : NULL);
            DEC(cv);
            if (vm.nframe != depth) RELOAD();
            break;
        }
        case OP_CALL_AMP: {
            GV *g = f->p->ptrs[code[pc]];
            int ctx = code[pc + 1];
            pc += 2;
            if (!g->cv) die_fmt("Undefined subroutine &%s called", g->name);
            f->pc = pc;
            pushmark();
            int depth = vm.nframe;
            if (!f->args) f->args = av_new();
            call_from_stack(g->cv, ctx, f->args);
            if (vm.nframe != depth) RELOAD();
            break;
        }
        case OP_METHOD: case OP_METHOD_DYN: {
            int ctx;
            SV *name = NULL;
            CV *direct = NULL;
            const char *super = NULL;
            if (op == OP_METHOD) {
                name = f->p->consts[code[pc]];
                ctx = code[pc + 1];
                int sp = code[pc + 2];
                if (sp >= 0) super = f->p->ptrs[sp];
                pc += 3;
                INC(name);
            } else {
                ctx = code[pc++];
                name = pops();
                if ((name->f & F_ROK) && name->rv->kind == K_CV) direct = (CV *)name->rv;
            }
            size_t m = vm.marks[vm.nmark - 1];
            if (vm.sp == m) die_fmt("Method call without an invocant");
            SV *inv = as_sv(vm.stack[m]);
            if ((Obj *)inv != vm.stack[m]) {
                DEC(vm.stack[m]);
                vm.stack[m] = (Obj *)inv;
            }
            const char *mname = sv_str(name, NULL);
            CV *cv = direct;
            if (!cv) {
                const char *cls;
                if (inv->f & F_ROK) {
                    if (!inv->rv->blessed) {
                        if (inv->rv->kind == K_IO) cls = "IO::Handle";
                        else die_fmt("Can't call method \"%s\" on unblessed reference", mname);
                    } else
                        cls = inv->rv->blessed;
                } else if (!sv_defined(inv))
                    die_fmt("Can't call method \"%s\" on an undefined value", mname);
                else {
                    cls = intern(sv_str(inv, NULL));
                    if (!*cls) die_fmt("Can't call method \"%s\" without a package or object reference", mname);
                    // a file handle by name: STDOUT->flush
                    GV *fh = gv_fetch("main", cls, strlen(cls), false);
                    if (fh && fh->io && !pkg_exists(cls)) cls = "IO::Handle";
                }
                // Class::->method or $obj->Other::method
                const char *dc = strrchr(mname, ':');
                if (dc && dc > mname && dc[-1] == ':') {
                    char pk[512];
                    snprintf(pk, sizeof pk, "%.*s", (int)(dc - 1 - mname), mname);
                    if (!strcmp(pk, "SUPER")) {
                        super = f->pkg;
                    } else {
                        cv = find_method(intern(pk), dc + 1);
                    }
                    mname = dc + 1;
                }
                if (!cv && super) {
                    char full[512];
                    snprintf(full, sizeof full, "%s::ISA", super);
                    GV *isa = gv_lookup(full, strlen(full), false);
                    if (isa && isa->av)
                        for (size_t i = 0; i < isa->av->len && !cv; i++)
                            cv = find_method(intern(sv_str(isa->av->a[isa->av->off + i], NULL)), mname);
                    if (!cv) cv = find_method_in("UNIVERSAL", mname, 0);
                } else if (!cv)
                    cv = find_method(cls, mname);
                if (!cv) {
                    CV *al = find_method_in(cls, "AUTOLOAD", 0);
                    if (al && strcmp(mname, "DESTROY")) {
                        char full[512];
                        snprintf(full, sizeof full, "%s::AUTOLOAD", al->pkg ? al->pkg : cls);
                        char nm[512];
                        snprintf(nm, sizeof nm, "%s::%s", cls, mname);
                        sv_set_pv(global_sv(full), nm);
                        cv = al;
                    } else if (!strcmp(mname, "import") || !strcmp(mname, "unimport")) {
                        // a missing import does nothing
                        drop_to(m);
                        popmark();
                        if (ctx == CTX_SCALAR) PUSH(sv_new());
                        DEC(name);
                        break;
                    } else if (!(inv->f & F_ROK) && !pkg_exists(cls))
                        die_fmt("Can't locate object method \"%s\" via package \"%s\" (perhaps you forgot to load \"%s\"?)", mname, cls, cls);
                    else
                        die_fmt("Can't locate object method \"%s\" via package \"%s\"", mname, cls);
                }
            }
            INC(cv);
            DEC(name);
            f->pc = pc;
            int depth = vm.nframe;
            call_from_stack(cv, ctx, NULL);
            DEC(cv);
            if (vm.nframe != depth) RELOAD();
            break;
        }
        case OP_RETURN: {
            size_t m = popmark();
            size_t n = vm.sp - m;
            int ctx = f->ctx;
            Obj **vals = NULL;
            size_t nv = 0;
            if (ctx == CTX_LIST) {
                vals = xmalloc((n + 1) * sizeof(Obj *));
                for (size_t i = 0; i < n; i++) {
                    Obj *o = vm.stack[m + i];
                    // values come back as copies, not as the callee's variables
                    vals[nv++] = o->kind == K_SV ? (o->rc == 1 && !(((SV *)o)->f & F_RO) ? inc(o) : (Obj *)sv_copy((SV *)o)) : (Obj *)as_sv(o);
                }
            } else if (ctx == CTX_SCALAR) {
                vals = xmalloc(sizeof(Obj *));
                if (n) {
                    Obj *o = vm.stack[vm.sp - 1];
                    vals[nv++] = o->kind == K_SV ? (o->rc == 1 && !(((SV *)o)->f & F_RO) ? inc(o) : (Obj *)sv_copy((SV *)o)) : (Obj *)as_sv(o);
                } else
                    vals[nv++] = (Obj *)sv_new();
            }
            drop_to(f->base_sp);
            vm.nmark = f->base_mark;
            save_restore(f->base_save);
            bool stop = f->stop, is_eval = f->is_eval;
            if (is_eval) {
                vm.neval--;
                sv_set_pvn(errsv, "", 0);
            }
            frame_pop();
            for (size_t i = 0; i < nv; i++) push(vals[i]);
            free(vals);
            if (stop || vm.nframe < stop_depth) {
                vm.jb = saved_jb;
                return;
            }
            RELOAD();
            break;
        }
        case OP_WANTARRAY:
            PUSH(f->ctx == CTX_LIST ? sv_iv(1) : f->ctx == CTX_SCALAR ? (SV *)inc((Obj *)sv_no) : sv_new());
            break;
        case OP_FUNC: {
            int id = code[pc], ctx = code[pc + 1];
            pc += 2;
            f->pc = pc;
            size_t m = popmark();
            size_t n = vm.sp - m;
            Obj **args = xmalloc((n + 1) * sizeof(Obj *));
            memcpy(args, vm.stack + m, n * sizeof(Obj *));
            vm.sp = m;
            int depth = vm.nframe;
            call_builtin(id, args, (int)n, ctx);
            for (size_t i = 0; i < n; i++) DEC(args[i]);
            free(args);
            if (vm.nframe != depth) RELOAD();
            break;
        }
        case OP_ITER_INIT: {
            int slot = code[pc], acc = code[pc + 1];
            pc += 2;
            size_t m = popmark();
            Iter *it = iter_new();
            it->list = av_new();
            size_t n = vm.sp - m;
            av_reserve(it->list, n);
            for (size_t i = 0; i < n; i++) {
                Obj *o = vm.stack[m + i];
                it->list->a[i] = o->kind == K_SV ? (SV *)o : as_sv(o);
                if (o->kind != K_SV) DEC(o);
            }
            it->list->len = n;
            vm.sp = m;
            if (acc) it->acc = av_new();
            iter_set(f, slot, (Obj *)it);
            break;
        }
        case OP_ITER_RANGE: {
            int slot = code[pc++];
            SV *to = pops(), *from = pops();
            Iter *it = iter_new();
            if ((from->f & F_POK) && !(from->f & F_NUMSTR) && !looks_like_number(from) && from->len) {
                // a string range: 'a'..'e'
                it->list = av_new();
                SV *cur = sv_copy(from);
                size_t tl;
                sv_str(to, &tl);
                for (int guard = 0; guard < 10000000; guard++) {
                    av_push(it->list, sv_copy(cur));
                    if (!sv_cmp_str(cur, to) || cur->len > tl) break;
                    SV *nx = str_increment(cur);
                    DEC(cur);
                    cur = nx;
                    if (cur->len > tl) break;
                }
                DEC(cur);
            } else {
                it->range = true;
                it->from = sv_ivval(from);
                it->to = sv_ivval(to);
            }
            DEC(from);
            DEC(to);
            iter_set(f, slot, (Obj *)it);
            break;
        }
        case OP_ITER_NEXT_PAD: {
            Iter *it = (Iter *)f->pad[code[pc]];
            int var = code[pc + 1], target = code[pc + 2];
            pc += 3;
            bool done;
            SV *e = iter_next(it, &done);
            if (done) {
                pc = target;
                break;
            }
            Obj *old = f->pad[var];
            f->pad[var] = (Obj *)e;
            DEC(old);
            break;
        }
        case OP_ITER_NEXT_GV: {
            Iter *it = (Iter *)f->pad[code[pc]];
            GV *g = f->p->ptrs[code[pc + 1]];
            int target = code[pc + 2];
            pc += 3;
            bool done;
            SV *e = iter_next(it, &done);
            if (done) {
                pc = target;
                break;
            }
            SV *old = g->sv;
            g->sv = e;
            DEC(old);
            break;
        }
        case OP_ITER_PUSH: {
            Iter *it = (Iter *)f->pad[code[pc++]];
            size_t m = popmark();
            for (size_t i = m; i < vm.sp; i++) {
                Obj *o = vm.stack[i];
                av_push(it->acc, o->kind == K_SV ? sv_copy((SV *)o) : as_sv(o));
            }
            drop_to(m);
            break;
        }
        case OP_ITER_KEEP: {
            Iter *it = (Iter *)f->pad[code[pc++]];
            SV *e = it->range ? sv_iv(it->from + (int64_t)it->i - 1) : (SV *)inc((Obj *)it->list->a[it->list->off + it->i - 1]);
            av_push(it->acc, e);
            break;
        }
        case OP_ITER_RESULT: {
            int slot = code[pc], ctx = code[pc + 1];
            pc += 2;
            Iter *it = (Iter *)f->pad[slot];
            AV *acc = it->acc;
            if (ctx == CTX_LIST)
                for (size_t i = 0; i < acc->len; i++) PUSHINC(acc->a[acc->off + i]);
            else if (ctx == CTX_SCALAR)
                PUSH(sv_iv(acc->len));
            iter_set(f, slot, NULL);
            break;
        }
        case OP_MARKSTATE: {
            int slot = code[pc++];
            SV *s = pad_sv(f, slot);
            s->iv = (int64_t)vm.sp;
            s->nv = (double)vm.nmark;
            s->len = vm.nsave;
            break;
        }
        case OP_UNWIND: {
            int arg = code[pc++];
            int slot = arg & ~(1 << 30);
            SV *s = pad_sv(f, slot);
            save_restore(s->len);
            if (!(arg & (1 << 30))) {
                drop_to((size_t)s->iv);
                vm.nmark = (size_t)s->nv;
            }
            break;
        }
        case OP_SAVE_GVSV: {
            GV *g = f->p->ptrs[code[pc++]];
            save_push(SAVE_GVSV, g, (Obj *)inc((Obj *)gv_sv(g)));
            break;
        }
        case OP_LOCAL_GVSV: case OP_LOCAL_GVAV: case OP_LOCAL_GVHV: {
            GV *g = f->p->ptrs[code[pc++]];
            if (op == OP_LOCAL_GVSV) {
                save_push(SAVE_GVSV, g, (Obj *)g->sv);
                g->sv = sv_new();
                PUSHINC(g->sv);
            } else if (op == OP_LOCAL_GVAV) {
                save_push(SAVE_GVAV, g, (Obj *)g->av);
                g->av = av_new();
                PUSHINC(g->av);
            } else {
                save_push(SAVE_GVHV, g, (Obj *)g->hv);
                g->hv = hv_new();
                PUSHINC(g->hv);
            }
            break;
        }
        case OP_LOCAL_ELEM: {
            int ishash = code[pc++];
            SV *key = pops();
            Obj *agg = pop();
            if (ishash) {
                if (agg->kind != K_HV) die_fmt("Not a HASH reference");
                size_t kl;
                const char *k = sv_str(key, &kl);
                SV *old = hv_fetch((HV *)agg, k, kl);
                save_push(SAVE_HELEM, inc(agg), old ? inc((Obj *)old) : NULL);
                vm.save[vm.nsave - 1].key = xstrndup(k, kl);
                vm.save[vm.nsave - 1].klen = kl;
                SV *n = sv_new();
                hv_store((HV *)agg, k, kl, n);
                PUSHINC(n);
            } else {
                if (agg->kind != K_AV) die_fmt("Not an ARRAY reference");
                int64_t i = sv_ivval(key);
                SV *old = av_fetch((AV *)agg, i);
                save_push(SAVE_AELEM, inc(agg), old ? inc((Obj *)old) : NULL);
                vm.save[vm.nsave - 1].idx = i;
                SV *n = sv_new();
                av_store((AV *)agg, i, n);
                PUSHINC(n);
            }
            DEC(key);
            DEC(agg);
            break;
        }
        case OP_LOCAL_DYN: {
            int sig = code[pc++];
            SV *r = pops();
            const char *name = sv_str(r, NULL);
            GV *g = gv_fetch(f->pkg, name, strlen(name), true);
            if (sig == '$') {
                save_push(SAVE_GVSV, g, (Obj *)g->sv);
                g->sv = sv_new();
                PUSHINC(g->sv);
            } else if (sig == '@') {
                save_push(SAVE_GVAV, g, (Obj *)g->av);
                g->av = av_new();
                PUSHINC(g->av);
            } else {
                save_push(SAVE_GVHV, g, (Obj *)g->hv);
                g->hv = hv_new();
                PUSHINC(g->hv);
            }
            DEC(r);
            break;
        }
        case OP_EVAL_CALL: {
            int ctx = code[pc++];
            SV *c = pops();
            CV *cv = (CV *)c->rv;
            INC(cv);
            DEC(c);
            f->pc = pc;
            eval_push(vm.nframe, ctx);
            if (!f->args) f->args = av_new();
            INC(f->args);
            Frame *nf = frame_push(cv->p, cv, f->args, ctx);
            nf->is_eval = true;
            nf->pkg = f->pkg;
            RELOAD();
            break;
        }
        case OP_EVAL_STR: {
            int ctx = code[pc];
            EvalScope *sc = f->p->ptrs[code[pc + 1]];
            pc += 2;
            f->pc = pc;
            int depth = vm.nframe;
            op_eval_str(f, ctx, sc);
            if (vm.nframe != depth) RELOAD();
            break;
        }
        case OP_MATCH: {
            int ri = code[pc], flags = code[pc + 1], pconst = code[pc + 2];
            pc += 3;
            op_match(f, ri, flags, pconst);
            break;
        }
        case OP_QR: {
            int ri = code[pc], fl = code[pc + 1];
            pc += 2;
            const char *flags = f->p->consts[fl]->pv;
            if (ri >= 0)
                PUSH(make_qr(f->p->ptrs[ri], flags));
            else {
                SV *pat = pops();
                size_t l;
                const char *s = sv_str(pat, &l);
                char err[600];
                Regex *re = rx_compile(s, l, rx_flags_from(flags), err, sizeof err);
                if (!re) die_fmt("%s", err);
                PUSH(make_qr(re, flags));
                rx_free(re);
                DEC(pat);
            }
            break;
        }
        case OP_SUBST_INIT: {
            int slot = code[pc], ri = code[pc + 1], flags = code[pc + 2], done = code[pc + 3];
            pc += 4;
            op_subst_init(f, slot, ri, flags, &pc, done);
            break;
        }
        case OP_SUBST_NEXT: {
            int slot = code[pc], loop = code[pc + 1];
            pc += 2;
            if (op_subst_next(f, slot)) pc = loop;
            break;
        }
        case OP_TRANS: {
            TransTable *t = f->p->ptrs[code[pc]];
            int sq = code[pc + 1];
            pc += 2;
            op_trans(f, t, sq);
            break;
        }
        case OP_MATCHVAR:
            op_matchvar(code[pc++]);
            break;
        case OP_PRINT:
            op_print(code[pc++]);
            break;
        case OP_SORT: {
            int fl = code[pc], ctx = code[pc + 1];
            pc += 2;
            f->pc = pc;
            op_sort(f, fl, ctx);
            break;
        }
        case OP_READLINE:
            op_readline(code[pc++]);
            break;
        case OP_FH:
            PUSH(fh_ref(f->p->ptrs[code[pc++]]));
            break;
        case OP_DEFINED_SUB: {
            GV *g = f->p->ptrs[code[pc++]];
            PUSH(bool_sv(g->cv && (g->cv->p || g->cv->fn || g->cv->constval)));
            break;
        }
        case OP_EXISTS: {
            int kind = code[pc++];
            SV *k = pops();
            Obj *agg = pop();
            bool r;
            if (kind == 'h') {
                if (agg->kind != K_HV) die_fmt("Not a HASH reference");
                size_t kl;
                const char *ks = sv_str(k, &kl);
                r = hv_fetch((HV *)agg, ks, kl) != NULL;
            } else {
                if (agg->kind != K_AV) die_fmt("Not an ARRAY reference");
                int64_t i = sv_ivval(k);
                AV *a = (AV *)agg;
                if (i < 0) i += a->len;
                r = i >= 0 && (size_t)i < a->len && a->a[a->off + i];
            }
            DEC(k);
            DEC(agg);
            PUSH(bool_sv(r));
            break;
        }
        case OP_DELETE: {
            int kind = code[pc], ctx = code[pc + 1];
            pc += 2;
            if (kind == 'h' || kind == 'a') {
                SV *k = pops();
                Obj *agg = pop();
                SV *v = NULL;
                if (kind == 'h') {
                    if (agg->kind != K_HV) die_fmt("Not a HASH reference");
                    size_t kl;
                    const char *ks = sv_str(k, &kl);
                    v = hv_delete((HV *)agg, ks, kl);
                } else {
                    if (agg->kind != K_AV) die_fmt("Not an ARRAY reference");
                    AV *a = (AV *)agg;
                    int64_t i = sv_ivval(k);
                    if (i < 0) i += a->len;
                    if (i >= 0 && (size_t)i < a->len) {
                        v = a->a[a->off + i];
                        a->a[a->off + i] = NULL;
                        if ((size_t)i == a->len - 1) {
                            a->len--;
                            while (a->len && !a->a[a->off + a->len - 1]) a->len--;
                        }
                    }
                }
                DEC(k);
                DEC(agg);
                PUSH(v ? v : sv_new());
            } else {
                Obj *agg = pop();
                size_t m = popmark();
                size_t n = vm.sp - m;
                Obj **out = xmalloc((n + 1) * sizeof(Obj *));
                for (size_t i = 0; i < n; i++) {
                    SV *k = (SV *)vm.stack[m + i];
                    SV *v = NULL;
                    if (kind == 'H') {
                        size_t kl;
                        const char *ks = sv_str(k, &kl);
                        v = hv_delete((HV *)agg, ks, kl);
                    } else {
                        AV *a = (AV *)agg;
                        int64_t ix = sv_ivval(k);
                        if (ix < 0) ix += a->len;
                        if (ix >= 0 && (size_t)ix < a->len) {
                            v = a->a[a->off + ix];
                            a->a[a->off + ix] = NULL;
                        }
                    }
                    out[i] = v ? (Obj *)v : (Obj *)sv_new();
                }
                drop_to(m);
                DEC(agg);
                if (ctx == CTX_LIST)
                    for (size_t i = 0; i < n; i++) push(out[i]);
                else {
                    for (size_t i = 0; i + 1 < n; i++) DEC(out[i]);
                    if (n) push(out[n - 1]);
                    else if (ctx == CTX_SCALAR) PUSH(sv_new());
                    if (ctx == CTX_VOID && n) DEC(pop());
                }
                free(out);
            }
            break;
        }
        case OP_UNDEF_X: {
            int kind = code[pc++];
            Obj *o = pop();
            if (kind == 's') sv_set_undef(container_of(o, "undef operator"));
            else if (kind == 'a') av_clear((AV *)o);
            else if (kind == 'h') hv_clear((HV *)o);
            else if (kind == 'c') {
                SV *r = (SV *)o;
                if ((r->f & F_ROK) && r->rv->kind == K_CV) ((CV *)r->rv)->p = NULL;
            }
            DEC(o);
            PUSH(sv_new());
            break;
        }
        case OP_RANGE: {
            pc++;
            SV *to = pops(), *from = pops();
            if ((from->f & F_POK) && !(from->f & F_NUMSTR) && !looks_like_number(from) && from->len) {
                SV *cur = sv_copy(from);
                size_t tl;
                sv_str(to, &tl);
                for (int guard = 0; guard < 10000000; guard++) {
                    PUSH(sv_copy(cur));
                    if (!sv_cmp_str(cur, to)) break;
                    SV *nx = str_increment(cur);
                    DEC(cur);
                    cur = nx;
                    if (cur->len > tl) break;
                }
                DEC(cur);
            } else {
                int64_t a = sv_ivval(from), b = sv_ivval(to);
                if (b - a > 50000000) die_fmt("Out of memory in range");
                for (int64_t i = a; i <= b; i++) PUSH(sv_iv(i));
            }
            DEC(from);
            DEC(to);
            break;
        }
        case OP_LIST_REPEAT: {
            int ctx = code[pc++];
            SV *cnt = pops();
            int64_t n = sv_ivval(cnt);
            DEC(cnt);
            size_t m = popmark();
            size_t len = vm.sp - m;
            if (ctx != CTX_LIST) {
                // in scalar context: the last item repeated as a string
                SV *last = len ? as_sv(vm.stack[vm.sp - 1]) : sv_pvn("", 0);
                INC(last);
                drop_to(m);
                SV *nn = sv_iv(n);
                SV *r = binop(OPB_REPEAT, last, nn);
                DEC(nn);
                DEC(last);
                PUSH(r);
                break;
            }
            SV **items = xmalloc((len + 1) * sizeof(SV *));
            for (size_t i = 0; i < len; i++) items[i] = sv_copy(as_sv(vm.stack[m + i]));
            drop_to(m);
            for (int64_t r = 0; r < n; r++)
                for (size_t i = 0; i < len; i++) PUSH(sv_copy(items[i]));
            for (size_t i = 0; i < len; i++) DEC(items[i]);
            free(items);
            break;
        }
        case OP_FILETEST:
            op_filetest(code[pc++]);
            break;
        case OP_BACKTICK:
            op_backtick(code[pc++]);
            break;
        case OP_BAREWORD: {
            GV *g = f->p->ptrs[code[pc]];
            SV *name = f->p->consts[code[pc + 1]];
            int ctx = code[pc + 2];
            pc += 3;
            if (g->cv && (g->cv->p || g->cv->fn || g->cv->constval)) {
                f->pc = pc;
                pushmark();
                int depth = vm.nframe;
                call_from_stack(g->cv, ctx, NULL);
                if (vm.nframe != depth) RELOAD();
            } else if (ctx != CTX_VOID)
                PUSHINC(name);
            break;
        }
        case OP_BINDSUB: {
            CV *cv = f->p->ptrs[code[pc++]];
            bind_captures(cv, f);
            break;
        }
        case OP_GLOB_ASSIGN: {
            const char *pkg = f->p->ptrs[code[pc++]];
            SV *name = pops();
            SV *val = pops();
            glob_assign(val, sv_str(name, NULL), pkg);
            DEC(name);
            PUSH(val);
            break;
        }
        case OP_SPLIT: {
            int ri = code[pc], mode = code[pc + 1], ctx = code[pc + 2];
            pc += 3;
            op_split(f, ri, mode, ctx);
            break;
        }
        case OP_DIE_NOLOOP: {
            int k = code[pc++];
            die_fmt("Can't \"%s\" outside a loop block", k == 'l' ? "last" : k == 'n' ? "next" : "redo");
            break;
        }
        case OP_SETPKG:
            f->pkg = f->p->ptrs[code[pc++]];
            break;
        default:
            die_fmt("internal error: bad opcode %d", op);
        }
    }
#undef RELOAD
}

// runs a compiled file (main program, require, do FILE); returns its value
static SV *run_main(Proto *p, int ctx) {
    AV *args = av_new();
    Frame *f = frame_push(p, NULL, args, ctx);
    f->stop = true;
    for (int i = 0; i < p->nbinds; i++) bind_captures(p->binds[i], f);
    run();
    if (ctx == CTX_SCALAR) return pops();
    return NULL;
}
