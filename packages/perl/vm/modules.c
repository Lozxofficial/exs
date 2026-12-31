// `use`, BEGIN, constants, and the modules built into perl: pragmas,
// Exporter, List::Util, Scalar::Util, POSIX, Data::Dumper, Carp, Cwd,
// File::Basename, Time::HiRes, Storable, IO::Handle and UNIVERSAL. A few
// more modules are written in Perl (perl_modules below) and compiled on
// first use.


// --- running code while parsing ----------------------------------------------

static CV *cv_for_proto(Proto *p, const char *name, const char *pkg) {
    CV *cv = cv_new();
    cv->p = p;
    cv->name = name;
    cv->pkg = pkg;
    cv->ncaps = p->ncaps;
    cv->caps = xcalloc(p->ncaps ? p->ncaps : 1, sizeof(Obj *));
    for (int i = 0; i < p->ncaps; i++) cv->caps[i] = (Obj *)sv_new();
    return cv;
}

// runs code at parse time; in list context the values go into an array
static AV *run_at_parse(Parser *P, Node *body, int ctx, int line) {
    const char *saved_file = cur_file;
    cur_file = P->file;
    Proto *p = compile_sub(NULL, body, "BEGIN", P->pkg, false, line);
    cur_file = saved_file;
    CV *cv = cv_for_proto(p, "BEGIN", P->pkg);
    size_t base = vm.sp;
    pushmark();
    call_cv(cv, av_new(), ctx, false);
    AV *out = av_new();
    for (size_t i = base; i < vm.sp; i++) {
        Obj *o = vm.stack[i];
        av_push(out, o->kind == K_SV ? sv_copy((SV *)o) : as_sv(o));
    }
    drop_to(base);
    DEC(cv);
    return out;
}

static AV *eval_list_at_parse(Parser *P, Node *e, int line) {
    if (!e) return av_new();
    Node *b = mk(N_BLOCK, line);
    add_kid(b, stmt_expr(e));
    return run_at_parse(P, b, CTX_LIST, line);
}

static void run_begin_block(Parser *P, Node *block) {
    AV *r = run_at_parse(P, block, CTX_VOID, block->line);
    DEC(r);
}

static void make_constant(const char *pkg, const char *name, AV *vals, bool list) {
    GV *g = gv_fetch(pkg, name, strlen(name), true);
    CV *cv = g->cv;
    if (!cv || cv->p || cv->fn) {
        if (cv) DEC(cv);
        cv = cv_new();
        g->cv = cv;
    }
    cv->name = g->name;
    cv->pkg = g->pkg;
    DEC(cv->constval);
    cv->constval = sv_rv((Obj *)vals);
    cv->is_const_list = list;
    g->declared = true;
}

static void define_constants(Parser *P, Node *list, int line) {
    AV *v = eval_list_at_parse(P, list, line);
    if (v->len == 0) {
        DEC(v);
        return;
    }
    SV *first = v->a[v->off];
    if ((first->f & F_ROK) && first->rv->kind == K_HV) {
        HV *h = (HV *)first->rv;
        for (size_t i = 0; i < h->ne; i++)
            if (h->e[i].v) {
                AV *one = av_new();
                av_push(one, sv_copy(h->e[i].v));
                char *k = xstrndup(h->e[i].k, h->e[i].klen);
                make_constant(P->pkg, k, one, false);
                free(k);
                DEC(one);
            }
    } else {
        const char *name = sv_str(first, NULL);
        AV *rest = av_new();
        for (size_t i = 1; i < v->len; i++) av_push(rest, sv_copy(v->a[v->off + i]));
        make_constant(P->pkg, name, rest, v->len != 2);
        DEC(rest);
    }
    DEC(v);
}

// --- calling Perl from C -----------------------------------------------------

static SV *call_scalar(CV *cv, AV *args) { // gives a count
    size_t base = vm.sp;
    pushmark();
    call_cv(cv, args, CTX_SCALAR, false);
    SV *r = vm.sp > base ? as_sv(pop()) : sv_new();
    drop_to(base);
    return r;
}

static void call_list_into(CV *cv, AV *args, AV *out) {
    size_t base = vm.sp;
    pushmark();
    call_cv(cv, args, CTX_LIST, false);
    for (size_t i = base; i < vm.sp; i++) {
        Obj *o = vm.stack[i];
        av_push(out, o->kind == K_SV ? sv_copy((SV *)o) : as_sv(o));
    }
    drop_to(base);
}

static CV *cv_arg(Obj **args, int n, int i) {
    if (i >= n || args[i]->kind != K_SV) die_fmt("Not a subroutine reference");
    return code_of((SV *)args[i], NULL);
}

static GV *def_fn(const char *full, BuiltinFn fn) {
    GV *g = gv_fetchs(full);
    if (g->cv) DEC(g->cv);
    g->cv = cv_new();
    g->cv->fn = fn;
    g->cv->name = g->name;
    g->cv->pkg = g->pkg;
    g->declared = true;
    return g;
}

static void def_block_fn(const char *full, BuiltinFn fn) {
    GV *g = def_fn(full, fn);
    g->cv->block_proto = true;
    g->block_proto = true;
}

static void set_list(const char *full, const char *names) { // space separated
    AV *a = global_av(full);
    av_clear(a);
    char *c = xstrdup(names);
    for (char *t = strtok(c, " "); t; t = strtok(NULL, " ")) av_push(a, sv_pv(t));
    free(c);
}

static const char *caller_pkg(void) {
    if (import_base >= 0 && import_base == vm.nframe && import_pkg) return import_pkg;
    Frame *f = cur_frame();
    return f ? f->pkg : "main";
}

// --- Exporter ----------------------------------------------------------------

static bool list_has(AV *a, const char *name) {
    if (!a) return false;
    for (size_t i = 0; i < a->len; i++) {
        SV *e = a->a[a->off + i];
        if (!e) continue;
        const char *s = sv_str(e, NULL);
        if (!strcmp(s, name) || (s[0] == '&' && !strcmp(s + 1, name))) return true;
    }
    return false;
}

static void export_one(const char *from, const char *to, const char *sym) {
    char sig = sym[0];
    const char *name = sym;
    if (sig == '$' || sig == '@' || sig == '%' || sig == '&' || sig == '*') name++;
    else sig = '&';
    GV *src = gv_fetch(from, name, strlen(name), true);
    GV *dst = gv_fetch(to, name, strlen(name), true);
    switch (sig) {
    case '$': {
        SV *v = gv_sv(src);
        INC(v);
        DEC(dst->sv);
        dst->sv = v;
        break;
    }
    case '@': {
        AV *v = gv_av(src);
        INC(v);
        DEC(dst->av);
        dst->av = v;
        break;
    }
    case '%': {
        HV *v = gv_hv(src);
        INC(v);
        DEC(dst->hv);
        dst->hv = v;
        break;
    }
    default:
        if (!src->cv) { // not defined yet: a stub filled in later
            src->cv = cv_new();
            src->cv->name = src->name;
            src->cv->pkg = src->pkg;
        }
        INC(src->cv);
        DEC(dst->cv);
        dst->cv = src->cv;
        dst->declared = true;
        if (src->block_proto) dst->block_proto = true;
    }
}

static void exporter_import(VM *v, Obj **args, int n, int ctx) {
    if (n == 0) return;
    const char *cls = sv_str((SV *)args[0], NULL);
    cls = intern(cls);
    const char *to = caller_pkg();
    char full[512];
    snprintf(full, sizeof full, "%s::EXPORT", cls);
    GV *ge = gv_lookup(full, strlen(full), false);
    snprintf(full, sizeof full, "%s::EXPORT_OK", cls);
    GV *gok = gv_lookup(full, strlen(full), false);
    snprintf(full, sizeof full, "%s::EXPORT_TAGS", cls);
    GV *gtags = gv_lookup(full, strlen(full), false);
    AV *exp = ge ? ge->av : NULL, *ok = gok ? gok->av : NULL;
    if (!strcmp(cls, "Exporter")) { // use Exporter 'import';
        for (int i = 1; i < n; i++)
            if (!strcmp(sv_str((SV *)args[i], NULL), "import")) export_one("Exporter", to, "import");
        return;
    }
    if (n == 1) {
        if (exp)
            for (size_t i = 0; i < exp->len; i++) export_one(cls, to, sv_str(exp->a[exp->off + i], NULL));
        return;
    }
    for (int i = 1; i < n; i++) {
        SV *a = as_sv(args[i]);
        const char *s = sv_str(a, NULL);
        if (s[0] == ':') {
            AV *list = NULL;
            if (!strcmp(s, ":all") || !strcmp(s, ":ALL")) {
                if (gtags && gtags->hv) {
                    SV *t = hv_fetchs(gtags->hv, s + 1);
                    if (t && (t->f & F_ROK)) list = (AV *)t->rv;
                }
                if (!list) {
                    if (exp)
                        for (size_t k = 0; k < exp->len; k++) export_one(cls, to, sv_str(exp->a[exp->off + k], NULL));
                    if (ok)
                        for (size_t k = 0; k < ok->len; k++) export_one(cls, to, sv_str(ok->a[ok->off + k], NULL));
                    continue;
                }
            } else if (!strcmp(s, ":DEFAULT")) {
                list = exp;
            } else if (gtags && gtags->hv) {
                SV *t = hv_fetchs(gtags->hv, s + 1);
                if (t && (t->f & F_ROK)) list = (AV *)t->rv;
            }
            if (!list) die_fmt("\"%s\" is not defined in %%%s::EXPORT_TAGS", s + 1, cls);
            for (size_t k = 0; k < list->len; k++) export_one(cls, to, sv_str(list->a[list->off + k], NULL));
            continue;
        }
        if (!list_has(exp, s[0] == '&' ? s + 1 : s) && !list_has(ok, s[0] == '&' ? s + 1 : s) && !list_has(exp, s) &&
            !list_has(ok, s)) {
            // modules built into perl export what they have
            char tmp[512];
            snprintf(tmp, sizeof tmp, "%s::%s", cls, s[0] == '&' ? s + 1 : s);
            GV *g = gv_lookup(tmp, strlen(tmp), false);
            if (!g || !(g->cv || g->sv || g->av || g->hv))
                die_fmt("\"%s\" is not exported by the %s module\nCan't continue after import errors", s, cls);
        }
        export_one(cls, to, s);
        if ((Obj *)a != args[i]) DEC(a);
    }
}

// --- UNIVERSAL ---------------------------------------------------------------

static const char *class_of(SV *s) {
    if (s->f & F_ROK) return s->rv->blessed;
    if (!sv_defined(s)) return NULL;
    return intern(sv_str(s, NULL));
}

static void u_isa(VM *v, Obj **args, int n, int ctx) {
    if (n < 2) die_fmt("Usage: UNIVERSAL::isa(reference, kind)");
    SV *o = (SV *)args[0];
    const char *want = sv_str((SV *)args[1], NULL);
    const char *cls = class_of(o);
    if (!cls) {
        PUSH(bool_sv((o->f & F_ROK) && !strcmp(reftype_name(o->rv), want)));
        return;
    }
    if ((o->f & F_ROK) && !strcmp(reftype_name(o->rv), want)) {
        PUSH(bool_sv(true));
        return;
    }
    PUSH(bool_sv(pkg_isa(cls, intern(want), 0)));
}

static void u_can(VM *v, Obj **args, int n, int ctx) {
    if (n < 2) die_fmt("Usage: UNIVERSAL::can(object-ref, method)");
    const char *cls = class_of((SV *)args[0]);
    CV *cv = cls ? find_method(cls, sv_str((SV *)args[1], NULL)) : NULL;
    PUSH(cv ? sv_rv((Obj *)cv) : sv_pvn("", 0));
}

static void u_version(VM *v, Obj **args, int n, int ctx) {
    const char *cls = class_of((SV *)args[0]);
    char full[512];
    snprintf(full, sizeof full, "%s::VERSION", cls ? cls : "main");
    GV *g = gv_lookup(full, strlen(full), false);
    SV *ver = g && g->sv ? g->sv : NULL;
    if (n > 1 && (!ver || sv_nvval(ver) < sv_nvval((SV *)args[1])))
        die_fmt("%s version %s required--this is only version %s", cls, sv_str((SV *)args[1], NULL), ver ? sv_str(ver, NULL) : "(undef)");
    PUSH(ver ? sv_copy(ver) : sv_new());
}

// --- List::Util --------------------------------------------------------------

static void lu_sum(VM *v, Obj **args, int n, int ctx) {
    bool sum0 = ctx & 0x100;
    (void)sum0;
    if (n == 0) return;
    SV *acc = sv_iv(0);
    for (int i = 0; i < n; i++) {
        SV *r = binop(OPB_ADD, acc, (SV *)args[i]);
        DEC(acc);
        acc = r;
    }
    if ((acc->f & F_IOK) && !(acc->f & F_ROK)) { // List::Util adds as floats
        double v = (double)acc->iv;
        DEC(acc);
        acc = sv_nv(v);
    }
    PUSH(acc);
}

static void lu_sum0(VM *v, Obj **args, int n, int ctx) {
    if (n == 0) {
        PUSH(sv_iv(0));
        return;
    }
    lu_sum(v, args, n, ctx);
}

static void lu_product(VM *v, Obj **args, int n, int ctx) {
    SV *acc = sv_iv(1);
    for (int i = 0; i < n; i++) {
        SV *r = binop(OPB_MUL, acc, (SV *)args[i]);
        DEC(acc);
        acc = r;
    }
    if ((acc->f & F_IOK) && !(acc->f & F_ROK)) {
        double v = (double)acc->iv;
        DEC(acc);
        acc = sv_nv(v);
    }
    PUSH(acc);
}

static void lu_minmax(int n, Obj **args, bool max, bool str) {
    if (n == 0) return;
    SV *best = (SV *)args[0];
    for (int i = 1; i < n; i++) {
        SV *x = (SV *)args[i];
        int c = str ? sv_cmp_str(x, best) : (sv_nvval(x) < sv_nvval(best) ? -1 : sv_nvval(x) > sv_nvval(best));
        if (max ? c > 0 : c < 0) best = x;
    }
    PUSH(sv_copy(best));
}
static void lu_min(VM *v, Obj **a, int n, int c) { lu_minmax(n, a, false, false); }
static void lu_max(VM *v, Obj **a, int n, int c) { lu_minmax(n, a, true, false); }
static void lu_minstr(VM *v, Obj **a, int n, int c) { lu_minmax(n, a, false, true); }
static void lu_maxstr(VM *v, Obj **a, int n, int c) { lu_minmax(n, a, true, true); }

// runs the block with $_ set to each element: mode 0 first, 1 any, 2 all, 3 none, 4 notall
static void lu_blocktest(Obj **args, int n, int mode) {
    CV *cv = cv_arg(args, n, 0);
    GV *u = gv_fetchs("main::_");
    SV *old = u->sv;
    for (int i = 1; i < n; i++) {
        u->sv = (SV *)args[i];
        SV *r = call_scalar(cv, av_new());
        bool t = sv_true(r);
        DEC(r);
        if ((mode == 0 || mode == 1) && t) {
            u->sv = old;
            PUSH(mode == 0 ? sv_copy((SV *)args[i]) : (SV *)inc((Obj *)sv_yes));
            return;
        }
        if ((mode == 2 || mode == 4) && !t) {
            u->sv = old;
            PUSH(bool_sv(mode == 4));
            return;
        }
        if (mode == 3 && t) {
            u->sv = old;
            PUSH(bool_sv(false));
            return;
        }
    }
    u->sv = old;
    if (mode == 0) PUSH(sv_new());
    else PUSH(bool_sv(mode == 2 || mode == 3));
}
static void lu_first(VM *v, Obj **a, int n, int c) { lu_blocktest(a, n, 0); }
static void lu_any(VM *v, Obj **a, int n, int c) { lu_blocktest(a, n, 1); }
static void lu_all(VM *v, Obj **a, int n, int c) { lu_blocktest(a, n, 2); }
static void lu_none(VM *v, Obj **a, int n, int c) { lu_blocktest(a, n, 3); }
static void lu_notall(VM *v, Obj **a, int n, int c) { lu_blocktest(a, n, 4); }

static void lu_reduce_common(Obj **args, int n, bool all) {
    CV *cv = cv_arg(args, n, 0);
    const char *pkg = cv->pkg ? cv->pkg : caller_pkg();
    GV *ga = gv_fetch(pkg, "a", 1, true), *gb = gv_fetch(pkg, "b", 1, true);
    if (n < 2) {
        if (!all) PUSH(sv_new());
        return;
    }
    SV *oa = ga->sv, *ob = gb->sv;
    SV *acc = sv_copy((SV *)args[1]);
    if (all) PUSH(sv_copy(acc));
    for (int i = 2; i < n; i++) {
        ga->sv = acc;
        gb->sv = (SV *)args[i];
        SV *r = call_scalar(cv, av_new());
        DEC(acc);
        acc = r;
        if (all) PUSH(sv_copy(acc));
    }
    ga->sv = oa;
    gb->sv = ob;
    if (!all) PUSH(acc);
    else DEC(acc);
}
static void lu_reduce(VM *v, Obj **a, int n, int c) { lu_reduce_common(a, n, false); }
static void lu_reductions(VM *v, Obj **a, int n, int c) { lu_reduce_common(a, n, true); }

static void lu_shuffle(VM *v, Obj **args, int n, int ctx) {
    Obj **c = xmalloc((n + 1) * sizeof(Obj *));
    memcpy(c, args, n * sizeof(Obj *));
    for (int i = n - 1; i > 0; i--) {
        int j = (int)(next_rand() * (i + 1));
        Obj *t = c[i];
        c[i] = c[j];
        c[j] = t;
    }
    for (int i = 0; i < n; i++) PUSH(sv_copy((SV *)c[i]));
    free(c);
}

static void lu_uniq_common(Obj **args, int n, int ctx, bool num) {
    HV *seen = hv_new();
    int count = 0;
    bool undef_seen = false;
    for (int i = 0; i < n; i++) {
        SV *x = (SV *)args[i];
        if (!num && !sv_defined(x)) {
            if (undef_seen) continue;
            undef_seen = true;
            count++;
            if (ctx == CTX_LIST) PUSH(sv_new());
            continue;
        }
        char tmp[64];
        size_t l;
        const char *k;
        if (num) {
            fmt_nv(tmp, sizeof tmp, sv_nvval(x));
            k = tmp;
            l = strlen(tmp);
        } else
            k = sv_str(x, &l);
        if (hv_fetch(seen, k, l)) continue;
        hv_store(seen, k, l, sv_iv(1));
        count++;
        if (ctx == CTX_LIST) PUSH(sv_copy(x));
    }
    DEC(seen);
    if (ctx != CTX_LIST) PUSH(sv_iv(count));
}
static void lu_uniq(VM *v, Obj **a, int n, int c) { lu_uniq_common(a, n, c, false); }
static void lu_uniqnum(VM *v, Obj **a, int n, int c) { lu_uniq_common(a, n, c, true); }

static void lu_pairs_common(Obj **args, int n, int ctx, int mode) {
    for (int i = 0; i < n; i += 2) {
        SV *k = (SV *)args[i], *val = i + 1 < n ? (SV *)args[i + 1] : NULL;
        if (mode == 0) {
            AV *p = av_new();
            av_push(p, sv_copy(k));
            av_push(p, val ? sv_copy(val) : sv_new());
            SV *r = sv_rv_noinc((Obj *)p);
            p->blessed = intern("List::Util::_Pair");
            PUSH(r);
        } else if (mode == 1)
            PUSH(sv_copy(k));
        else
            PUSH(val ? sv_copy(val) : sv_new());
    }
}
static void lu_pairs(VM *v, Obj **a, int n, int c) { lu_pairs_common(a, n, c, 0); }
static void lu_pairkeys(VM *v, Obj **a, int n, int c) { lu_pairs_common(a, n, c, 1); }
static void lu_pairvalues(VM *v, Obj **a, int n, int c) { lu_pairs_common(a, n, c, 2); }

static void lu_pairmap_common(Obj **args, int n, int ctx, bool grep) {
    CV *cv = cv_arg(args, n, 0);
    const char *pkg = cv->pkg ? cv->pkg : caller_pkg();
    GV *ga = gv_fetch(pkg, "a", 1, true), *gb = gv_fetch(pkg, "b", 1, true);
    SV *oa = ga->sv, *ob = gb->sv;
    AV *out = av_new();
    SV *undef = sv_new();
    for (int i = 1; i < n; i += 2) {
        ga->sv = (SV *)args[i];
        gb->sv = i + 1 < n ? (SV *)args[i + 1] : undef;
        if (grep) {
            SV *r = call_scalar(cv, av_new());
            if (sv_true(r)) {
                av_push(out, sv_copy(ga->sv));
                av_push(out, sv_copy(gb->sv));
            }
            DEC(r);
        } else
            call_list_into(cv, av_new(), out);
    }
    ga->sv = oa;
    gb->sv = ob;
    DEC(undef);
    if (ctx == CTX_LIST)
        for (size_t i = 0; i < out->len; i++) PUSHINC(out->a[out->off + i]);
    else
        PUSH(sv_iv(grep ? out->len / 2 : out->len));
    DEC(out);
}
static void lu_pairmap(VM *v, Obj **a, int n, int c) { lu_pairmap_common(a, n, c, false); }
static void lu_pairgrep(VM *v, Obj **a, int n, int c) { lu_pairmap_common(a, n, c, true); }

static void lu_headtail(Obj **args, int n, bool head) {
    if (n < 1) return;
    int64_t k = sv_ivval((SV *)args[0]);
    int len = n - 1;
    if (k < 0) k = len + k;
    if (k < 0) k = 0;
    if (k > len) k = len;
    int from = head ? 1 : 1 + len - (int)k;
    for (int i = 0; i < k; i++) PUSH(sv_copy((SV *)args[from + i]));
}
static void lu_head(VM *v, Obj **a, int n, int c) { lu_headtail(a, n, true); }
static void lu_tail(VM *v, Obj **a, int n, int c) { lu_headtail(a, n, false); }

// --- Scalar::Util ------------------------------------------------------------

static void su_blessed(VM *v, Obj **args, int n, int ctx) {
    SV *s = n ? (SV *)args[0] : NULL;
    if (s && (s->f & F_ROK) && s->rv->blessed) PUSH(sv_pv(s->rv->blessed));
    else PUSH(sv_new());
}

static void su_reftype(VM *v, Obj **args, int n, int ctx) {
    SV *s = n ? (SV *)args[0] : NULL;
    if (s && (s->f & F_ROK)) PUSH(sv_pv(reftype_name(s->rv)));
    else PUSH(sv_new());
}

static void su_refaddr(VM *v, Obj **args, int n, int ctx) {
    SV *s = n ? (SV *)args[0] : NULL;
    if (s && (s->f & F_ROK)) PUSH(sv_iv((int64_t)(uintptr_t)s->rv));
    else PUSH(sv_new());
}

static void su_lln(VM *v, Obj **args, int n, int ctx) {
    SV *s = n ? (SV *)args[0] : NULL;
    PUSH(bool_sv(s && sv_defined(s) && looks_like_number(s)));
}

static void su_dualvar(VM *v, Obj **args, int n, int ctx) {
    SV *r = sv_copy((SV *)args[1]);
    int64_t iv;
    double nv;
    if (sv_numval((SV *)args[0], &iv, &nv)) {
        r->iv = iv;
        r->f |= F_IOK;
    } else {
        r->nv = nv;
        r->f |= F_NOK;
    }
    PUSH(r);
}

static void su_noop(VM *v, Obj **args, int n, int ctx) {}
static void su_readonly(VM *v, Obj **args, int n, int ctx) { PUSH(bool_sv(n && (((SV *)args[0])->f & F_RO))); }
static void su_openhandle(VM *v, Obj **args, int n, int ctx) {
    IO *io = n ? io_of((SV *)args[0], false) : NULL;
    if (io && (io->f || io->mem || io->memsv)) PUSHINC(args[0]);
    else PUSH(sv_new());
}

// --- POSIX -------------------------------------------------------------------

static void px_floor(VM *v, Obj **a, int n, int c) { PUSH(sv_num(floor(sv_nvval((SV *)a[0])))); }
static void px_ceil(VM *v, Obj **a, int n, int c) { PUSH(sv_num(ceil(sv_nvval((SV *)a[0])))); }
static void px_round(VM *v, Obj **a, int n, int c) { PUSH(sv_num(round(sv_nvval((SV *)a[0])))); }
static void px_trunc(VM *v, Obj **a, int n, int c) { PUSH(sv_num(trunc(sv_nvval((SV *)a[0])))); }
static void px_fmod(VM *v, Obj **a, int n, int c) { PUSH(sv_num(fmod(sv_nvval((SV *)a[0]), sv_nvval((SV *)a[1])))); }
static void px_pow(VM *v, Obj **a, int n, int c) { PUSH(sv_num(pow(sv_nvval((SV *)a[0]), sv_nvval((SV *)a[1])))); }
static void px_tan(VM *v, Obj **a, int n, int c) { PUSH(sv_nv(tan(sv_nvval((SV *)a[0])))); }
static void px_log10(VM *v, Obj **a, int n, int c) { PUSH(sv_nv(log10(sv_nvval((SV *)a[0])))); }
static void px_log2(VM *v, Obj **a, int n, int c) { PUSH(sv_nv(log2(sv_nvval((SV *)a[0])))); }
static void px_isatty(VM *v, Obj **a, int n, int c) {
    IO *io = n ? io_of((SV *)a[0], false) : NULL;
    int fd = io && io->f ? fileno(io->f) : n ? (int)sv_ivval((SV *)a[0]) : 0;
    PUSH(bool_sv(isatty(fd)));
}
static void px_exit(VM *v, Obj **a, int n, int c) {
    fflush(NULL);
    _exit(n ? (int)sv_ivval((SV *)a[0]) : 0);
}
static void px_getpid(VM *v, Obj **a, int n, int c) { PUSH(sv_iv(getpid())); }
static void px_strtol(VM *v, Obj **a, int n, int c) {
    const char *s = sv_str((SV *)a[0], NULL);
    char *end;
    long r = strtol(s, &end, n > 1 ? (int)sv_ivval((SV *)a[1]) : 10);
    PUSH(sv_iv(r));
    if (c == CTX_LIST) PUSH(sv_iv((int64_t)strlen(end)));
}

static void tm_from_args(struct tm *t, Obj **a, int n, int from) {
    memset(t, 0, sizeof *t);
    int *f[] = {&t->tm_sec, &t->tm_min, &t->tm_hour, &t->tm_mday, &t->tm_mon, &t->tm_year, &t->tm_wday, &t->tm_yday, &t->tm_isdst};
    for (int i = 0; i < 9 && from + i < n; i++) *f[i] = (int)sv_ivval((SV *)a[from + i]);
}

static void px_strftime(VM *v, Obj **a, int n, int c) {
    struct tm t;
    tm_from_args(&t, a, n, 1);
    // fill in wday/yday
    struct tm cp = t;
    cp.tm_isdst = -1;
    time_t tt = mktime(&cp);
    if (tt != (time_t)-1) {
        t.tm_wday = cp.tm_wday;
        t.tm_yday = cp.tm_yday;
    }
    char buf[1024];
    size_t l = strftime(buf, sizeof buf, sv_str((SV *)a[0], NULL), &t);
    PUSH(sv_pvn(buf, l));
}

static void px_mktime(VM *v, Obj **a, int n, int c) {
    struct tm t;
    tm_from_args(&t, a, n, 0);
    t.tm_isdst = -1;
    time_t r = mktime(&t);
    PUSH(r == (time_t)-1 ? sv_new() : sv_iv(r));
}

static int64_t days_from_civil(int64_t y, int m, int d) {
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static void tl_timegm(VM *v, Obj **a, int n, int c) {
    struct tm t;
    tm_from_args(&t, a, n, 0);
    int64_t y = t.tm_year;
    if (y < 1000) y += 1900;
    int64_t d = days_from_civil(y, t.tm_mon + 1, t.tm_mday);
    PUSH(sv_iv(d * 86400 + t.tm_hour * 3600 + t.tm_min * 60 + t.tm_sec));
}

static void tl_timelocal(VM *v, Obj **a, int n, int c) {
    struct tm t;
    tm_from_args(&t, a, n, 0);
    if (t.tm_year >= 1000) t.tm_year -= 1900;
    t.tm_isdst = -1;
    PUSH(sv_iv(mktime(&t)));
}

// --- Carp --------------------------------------------------------------------

static SV *carp_message(Obj **args, int n, bool full) {
    SV *msg = join_args(args, n, 0, "", 0);
    if (msg->len && msg->pv[msg->len - 1] == '\n') return msg;
    // where the sub that called croak was called from
    Frame *f = cur_frame();
    char w[512];
    if (vm.nframe >= 2 && f && f->callfile)
        snprintf(w, sizeof w, " at %s line %d.\n", f->callfile, f->line);
    else
        where(w, sizeof w);
    sv_cat(msg, w, strlen(w));
    if (full)
        for (int i = vm.nframe - 2; i >= 1; i--) {
            Frame *g = &vm.frames[i];
            char t[600];
            snprintf(t, sizeof t, "\t%s() called at %s line %d\n", g->cv && g->cv->name ? g->cv->name : "main::__ANON__",
                     g->callfile ? g->callfile : "-", g->line);
            sv_cat(msg, t, strlen(t));
        }
    return msg;
}

static void carp_croak(VM *v, Obj **a, int n, int c) {
    if (n == 1 && (((SV *)a[0])->f & F_ROK)) die_sv(sv_copy((SV *)a[0]));
    die_sv(carp_message(a, n, false));
}
static void carp_confess(VM *v, Obj **a, int n, int c) { die_sv(carp_message(a, n, true)); }
static void carp_carp(VM *v, Obj **a, int n, int c) {
    SV *m = carp_message(a, n, false);
    print_warning(m->pv, m->len);
    DEC(m);
    PUSH(sv_iv(1));
}
static void carp_cluck(VM *v, Obj **a, int n, int c) {
    SV *m = carp_message(a, n, true);
    print_warning(m->pv, m->len);
    DEC(m);
    PUSH(sv_iv(1));
}

// --- Cwd, File::Basename, Time::HiRes ----------------------------------------

static void cwd_getcwd(VM *v, Obj **a, int n, int c) {
    char buf[4096];
    PUSH(getcwd(buf, sizeof buf) ? sv_pv(buf) : sv_new());
}

static void cwd_abs_path(VM *v, Obj **a, int n, int c) {
    char buf[4096], out[4096];
    const char *p = n && sv_defined((SV *)a[0]) ? sv_str((SV *)a[0], NULL) : ".";
    if (p[0] != '/') {
        if (!getcwd(buf, sizeof buf)) strcpy(buf, "/");
        size_t l = strlen(buf);
        snprintf(buf + l, sizeof buf - l, "/%s", p);
    } else
        snprintf(buf, sizeof buf, "%s", p);
    // normalize . and ..
    size_t o = 0;
    out[0] = 0;
    for (char *t = strtok(buf, "/"); t; t = strtok(NULL, "/")) {
        if (!strcmp(t, ".")) continue;
        if (!strcmp(t, "..")) {
            while (o > 0 && out[o - 1] != '/') o--;
            if (o > 0) o--;
            out[o] = 0;
            continue;
        }
        o += snprintf(out + o, sizeof out - o, "/%s", t);
    }
    if (o == 0) strcpy(out, "/");
    PUSH(sv_pv(out));
}

static void split_path(const char *p, size_t l, size_t *dir_end, size_t *base_start) {
    // trailing slashes are not part of the name
    while (l > 1 && p[l - 1] == '/') l--;
    size_t i = l;
    while (i > 0 && p[i - 1] != '/') i--;
    *base_start = i;
    *dir_end = i;
}

static void fb_basename(VM *v, Obj **a, int n, int c) {
    size_t l;
    const char *p = sv_str((SV *)a[0], &l);
    size_t e = l;
    while (e > 1 && p[e - 1] == '/') e--;
    size_t ds, bs;
    split_path(p, l, &ds, &bs);
    size_t bl = e - bs;
    for (int i = 1; i < n; i++) {
        size_t sl;
        const char *s = sv_str((SV *)a[i], &sl);
        if (sl < bl && !memcmp(p + e - sl, s, sl)) {
            bl -= sl;
            break;
        }
    }
    PUSH(sv_pvn(p + bs, bl));
}

static void fb_dirname(VM *v, Obj **a, int n, int c) {
    size_t l;
    const char *p = sv_str((SV *)a[0], &l);
    while (l > 1 && p[l - 1] == '/') l--;
    size_t i = l;
    while (i > 0 && p[i - 1] != '/') i--;
    if (i == 0) {
        PUSH(sv_pv("."));
        return;
    }
    while (i > 1 && p[i - 1] == '/') i--;
    PUSH(sv_pvn(p, i));
}

static void fb_fileparse(VM *v, Obj **a, int n, int c) {
    size_t l;
    const char *p = sv_str((SV *)a[0], &l);
    size_t i = l;
    while (i > 0 && p[i - 1] != '/') i--;
    SV *dir = i ? sv_pvn(p, i) : sv_pv("./");
    const char *base = p + i;
    size_t bl = l - i;
    SV *suffix = sv_pvn("", 0);
    for (int k = 1; k < n; k++) {
        SV *s = (SV *)a[k];
        // a pattern: matched at the end of the name
        size_t sl;
        const char *pat = sv_str(s, &sl);
        Buf b = {0};
        buf_adds(&b, "(?:");
        buf_add(&b, pat, sl);
        buf_adds(&b, ")\\z");
        char err[256];
        Regex *re = rx_compile(b.p, b.len, 0, err, sizeof err);
        free(b.p);
        if (!re) continue;
        int64_t caps[2 * 64];
        bool hit = false;
        for (size_t st = 1; st <= bl && !hit; st++)
            if (rx_exec(re, base, bl, st, caps, false) && caps[1] == (int64_t)bl) {
                sv_set_pvn(suffix, base + caps[0], bl - caps[0]);
                bl = caps[0];
                hit = true;
            }
        rx_free(re);
        if (hit) break;
    }
    PUSH(sv_pvn(base, bl));
    if (c == CTX_LIST) {
        PUSH(dir);
        PUSH(suffix);
    } else {
        DEC(dir);
        DEC(suffix);
    }
}

static double now_hires(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void th_time(VM *v, Obj **a, int n, int c) { PUSH(sv_nv(now_hires())); }
static void th_sleep(VM *v, Obj **a, int n, int c) {
    double s = n ? sv_nvval((SV *)a[0]) : 0;
    flush_all();
    if (s > 0) usleep((useconds_t)(s * 1e6));
    PUSH(sv_nv(s));
}
static void th_usleep(VM *v, Obj **a, int n, int c) {
    double s = n ? sv_nvval((SV *)a[0]) : 0;
    flush_all();
    if (s > 0) usleep((useconds_t)s);
    PUSH(sv_nv(s));
}
static void th_gettimeofday(VM *v, Obj **a, int n, int c) {
    double t = now_hires();
    if (c == CTX_LIST) {
        PUSH(sv_iv((int64_t)t));
        PUSH(sv_iv((int64_t)((t - floor(t)) * 1e6)));
    } else
        PUSH(sv_nv(t));
}
static void th_tv_interval(VM *v, Obj **a, int n, int c) {
    double t0 = 0, t1 = now_hires();
    for (int k = 0; k < n && k < 2; k++) {
        SV *r = (SV *)a[k];
        if (!(r->f & F_ROK) || r->rv->kind != K_AV) continue;
        AV *av = (AV *)r->rv;
        SV *s = av_fetch(av, 0), *u = av_fetch(av, 1);
        double t = (s ? sv_nvval(s) : 0) + (u ? sv_nvval(u) / 1e6 : 0);
        if (k == 0) t0 = t;
        else t1 = t;
    }
    PUSH(sv_nv(t1 - t0));
}

// --- Storable::dclone --------------------------------------------------------

static SV *deep_copy(SV *s, int depth) {
    if (depth > 1000) die_fmt("dclone: structure too deep");
    if (!(s->f & F_ROK)) return sv_copy(s);
    Obj *o = s->rv;
    Obj *c;
    if (o->kind == K_AV) {
        AV *a = (AV *)o, *n = av_new();
        for (size_t i = 0; i < a->len; i++) {
            SV *e = a->a[a->off + i];
            av_push(n, e ? deep_copy(e, depth + 1) : sv_new());
        }
        c = (Obj *)n;
    } else if (o->kind == K_HV) {
        HV *h = (HV *)o, *n = hv_new();
        for (size_t i = 0; i < h->ne; i++)
            if (h->e[i].v) hv_store(n, h->e[i].k, h->e[i].klen, deep_copy(h->e[i].v, depth + 1));
        c = (Obj *)n;
    } else if (o->kind == K_SV) {
        c = (Obj *)deep_copy((SV *)o, depth + 1);
    } else
        return sv_copy(s);
    c->blessed = o->blessed;
    return sv_rv_noinc(c);
}

static void st_dclone(VM *v, Obj **a, int n, int c) { PUSH(deep_copy((SV *)a[0], 0)); }

// --- Data::Dumper ------------------------------------------------------------

typedef struct Dumper {
    Buf b;
    int indent;
    bool sortkeys, terse, useqq;
    int col;         // column of the current line
    Obj **seen;
    int nseen;
} Dumper;

static void dd_add(Dumper *d, const char *s, size_t n) {
    buf_add(&d->b, s, n);
    for (size_t i = 0; i < n; i++) d->col = s[i] == '\n' ? 0 : d->col + 1;
}
static void dd_adds(Dumper *d, const char *s) { dd_add(d, s, strlen(s)); }

static void dd_newline(Dumper *d, int col, int depth) {
    if (d->indent == 0) return;
    dd_adds(d, "\n");
    int n = d->indent >= 2 ? col : depth * 2;
    for (int i = 0; i < n; i++) dd_add(d, " ", 1);
}

static bool dd_is_plain_num(const char *s, size_t l) {
    // /^(?:0|-?[1-9]\d{0,8})\z/
    if (l == 1 && s[0] == '0') return true;
    size_t i = 0;
    if (i < l && s[i] == '-') i++;
    if (i >= l || s[i] < '1' || s[i] > '9') return false;
    size_t digits = l - i;
    if (digits > 9) return false;
    for (; i < l; i++)
        if (!isdigit((unsigned char)s[i])) return false;
    return true;
}

static void dd_quote(Dumper *d, const char *s, size_t l) {
    if (d->useqq) {
        dd_add(d, "\"", 1);
        for (size_t i = 0; i < l; i++) {
            unsigned char c = s[i];
            char t[8];
            if (c == '"' || c == '\\' || c == '$' || c == '@') {
                t[0] = '\\';
                t[1] = c;
                dd_add(d, t, 2);
            } else if (c == '\n') dd_adds(d, "\\n");
            else if (c == '\t') dd_adds(d, "\\t");
            else if (c == '\r') dd_adds(d, "\\r");
            else if (c < 32 || c == 127) {
                snprintf(t, sizeof t, "\\%o", c);
                dd_adds(d, t);
            } else
                dd_add(d, (char *)&c, 1);
        }
        dd_add(d, "\"", 1);
        return;
    }
    dd_add(d, "'", 1);
    for (size_t i = 0; i < l; i++) {
        if (s[i] == '\'' || s[i] == '\\') dd_add(d, "\\", 1);
        dd_add(d, s + i, 1);
    }
    dd_add(d, "'", 1);
}

static int hent_cmp(const void *a, const void *b) {
    const HEnt *x = *(HEnt *const *)a, *y = *(HEnt *const *)b;
    size_t n = x->klen < y->klen ? x->klen : y->klen;
    int c = memcmp(x->k, y->k, n);
    return c ? c : (x->klen > y->klen) - (x->klen < y->klen);
}

static void dd_value(Dumper *d, SV *s, int depth, const char *name);

static void dd_ref(Dumper *d, Obj *o, int depth, const char *name) {
    for (int i = 0; i < d->nseen; i++)
        if (d->seen[i] == o) {
            dd_adds(d, name);
            return;
        }
    d->seen = xrealloc(d->seen, (d->nseen + 1) * sizeof(Obj *));
    d->seen[d->nseen++] = o;
    if (o->blessed) dd_adds(d, "bless( ");
    int open_col = d->col;
    switch (o->kind) {
    case K_AV: {
        AV *a = (AV *)o;
        dd_add(d, "[", 1);
        for (size_t i = 0; i < a->len; i++) {
            dd_newline(d, open_col + 2, depth + 1);
            if (d->indent >= 3) {
                char t[32];
                snprintf(t, sizeof t, "#%zu", i);
                dd_adds(d, t);
                dd_newline(d, open_col + 2, depth + 1);
            }
            SV *e = a->a[a->off + i];
            SV *u = e ? e : sv_new();
            dd_value(d, u, depth + 1, name);
            if (!e) DEC(u);
            if (i + 1 < a->len) dd_add(d, ",", 1);
        }
        if (a->len) dd_newline(d, open_col, depth);
        dd_add(d, "]", 1);
        break;
    }
    case K_HV: {
        HV *h = (HV *)o;
        dd_add(d, "{", 1);
        HEnt **ents = xmalloc((h->n + 1) * sizeof(HEnt *));
        size_t ne = 0;
        for (size_t i = 0; i < h->ne; i++)
            if (h->e[i].v) ents[ne++] = &h->e[i];
        if (d->sortkeys) qsort(ents, ne, sizeof(HEnt *), hent_cmp);
        for (size_t i = 0; i < ne; i++) {
            dd_newline(d, open_col + 2, depth + 1);
            dd_quote(d, ents[i]->k, ents[i]->klen);
            dd_adds(d, d->indent ? " => " : " => ");
            dd_value(d, ents[i]->v, depth + 1, name);
            if (i + 1 < ne) dd_add(d, ",", 1);
        }
        if (ne) dd_newline(d, open_col, depth);
        dd_add(d, "}", 1);
        free(ents);
        break;
    }
    case K_CV:
        dd_adds(d, "sub { \"DUMMY\" }");
        break;
    case K_SV:
        dd_add(d, "\\", 1);
        dd_value(d, (SV *)o, depth + 1, name);
        break;
    case K_IO:
        dd_adds(d, "\\*{'::$fh'}");
        break;
    default:
        dd_adds(d, "undef");
    }
    if (o->blessed) {
        dd_adds(d, ", ");
        dd_quote(d, o->blessed, strlen(o->blessed));
        dd_adds(d, " )");
    }
}

static void dd_value(Dumper *d, SV *s, int depth, const char *name) {
    if (s->f & F_ROK) {
        dd_ref(d, s->rv, depth, name);
        return;
    }
    if (!sv_defined(s)) {
        dd_adds(d, "undef");
        return;
    }
    size_t l;
    const char *p = sv_str(s, &l);
    // like the XS Data::Dumper: integers bare, strings and floats quoted
    if ((s->f & F_IOK) && dd_is_plain_num(p, l)) dd_add(d, p, l);
    else dd_quote(d, p, l);
}

static int dd_cfg(const char *name, int def) {
    char full[128];
    snprintf(full, sizeof full, "Data::Dumper::%s", name);
    GV *g = gv_lookup(full, strlen(full), false);
    if (!g || !g->sv || !sv_defined(g->sv)) return def;
    return (int)sv_ivval(g->sv);
}

static SV *dd_dump(SV **vals, int n, SV **names) {
    Dumper d = {0};
    d.indent = dd_cfg("Indent", 2);
    d.sortkeys = dd_cfg("Sortkeys", 0) != 0;
    d.terse = dd_cfg("Terse", 0) != 0;
    d.useqq = dd_cfg("Useqq", 0) != 0;
    for (int i = 0; i < n; i++) {
        char name[256];
        if (names && names[i] && sv_defined(names[i])) {
            const char *nm = sv_str(names[i], NULL);
            if (nm[0] == '$') snprintf(name, sizeof name, "%s", nm);
            else snprintf(name, sizeof name, "$%s", nm[0] == '*' ? nm + 1 : nm);
        } else
            snprintf(name, sizeof name, "$VAR%d", i + 1);
        d.col = 0;
        if (!d.terse) {
            dd_adds(&d, name);
            dd_adds(&d, " = ");
        }
        dd_value(&d, vals[i], d.terse ? 0 : 0, name);
        if (!d.terse) dd_add(&d, ";", 1);
        if (d.indent) dd_add(&d, "\n", 1);
        free(d.seen);
        d.seen = NULL;
        d.nseen = 0;
    }
    SV *r = sv_pvn(d.b.p ? d.b.p : "", d.b.len);
    free(d.b.p);
    return r;
}

static void dd_Dumper(VM *v, Obj **a, int n, int c) {
    SV **vals = xmalloc((n + 1) * sizeof(SV *));
    for (int i = 0; i < n; i++) vals[i] = (SV *)a[i];
    PUSH(dd_dump(vals, n, NULL));
    free(vals);
}

// Data::Dumper->Dump([values], [names])
static void dd_Dump(VM *v, Obj **a, int n, int c) {
    if (n < 2 || !(((SV *)a[1])->f & F_ROK)) die_fmt("Usage: Data::Dumper->Dump([values], [names])");
    AV *vals = (AV *)((SV *)a[1])->rv;
    AV *names = n > 2 && (((SV *)a[2])->f & F_ROK) ? (AV *)((SV *)a[2])->rv : NULL;
    SV **vv = xmalloc((vals->len + 1) * sizeof(SV *));
    SV **nn = xmalloc((vals->len + 1) * sizeof(SV *));
    SV *undef = sv_new();
    for (size_t i = 0; i < vals->len; i++) {
        vv[i] = vals->a[vals->off + i] ? vals->a[vals->off + i] : undef;
        nn[i] = names ? av_fetch(names, i) : NULL;
    }
    PUSH(dd_dump(vv, (int)vals->len, nn));
    DEC(undef);
    free(vv);
    free(nn);
}

// --- IO::Handle methods ------------------------------------------------------

static void ioh_autoflush(VM *v, Obj **a, int n, int c) {
    IO *io = io_of((SV *)a[0], true);
    bool on = n < 2 || sv_true((SV *)a[1]);
    if (io->f) {
        fflush(io->f);
        setvbuf(io->f, NULL, on ? _IONBF : (io->f == stdout ? _IOLBF : _IOFBF), 0);
    }
    if (io == gv_io(gv_stdout)) sv_set_iv(global_sv("main::|"), on);
    PUSH(sv_iv(0));
}

static void ioh_print_common(Obj **a, int n, int kind) {
    IO *io = io_of((SV *)a[0], true);
    SV *s;
    if (kind == 2) {
        SV **sa = xmalloc(n * sizeof(SV *));
        for (int i = 1; i < n; i++) sa[i - 1] = (SV *)a[i];
        s = do_sprintf(sa, n - 1);
        free(sa);
    } else {
        SV *sep = gv_lookup("main::,", 7, false) ? global_sv("main::,") : NULL;
        size_t sl = 0;
        const char *sp = sep && sv_defined(sep) ? sv_str(sep, &sl) : "";
        s = join_args(a, n, 1, sp, sl);
        if (kind == 1) sv_cat(s, "\n", 1);
        else {
            SV *ors = gv_lookup("main::\\", 8, false) ? global_sv("main::\\") : NULL;
            if (ors && sv_defined(ors)) sv_cat_sv(s, ors);
        }
    }
    bool ok = io_write(io, s->pv ? s->pv : "", s->len);
    if (io->f && autoflush_on() && io == gv_io(gv_stdout)) fflush(io->f);
    DEC(s);
    PUSH(bool_sv(ok));
}
static void ioh_print(VM *v, Obj **a, int n, int c) { ioh_print_common(a, n, 0); }
static void ioh_say(VM *v, Obj **a, int n, int c) { ioh_print_common(a, n, 1); }
static void ioh_printf(VM *v, Obj **a, int n, int c) { ioh_print_common(a, n, 2); }
static void ioh_flush(VM *v, Obj **a, int n, int c) {
    IO *io = io_of((SV *)a[0], true);
    if (io->f) fflush(io->f);
    PUSH(bool_sv(true));
}
static void ioh_close(VM *v, Obj **a, int n, int c) { PUSH(bool_sv(do_close(io_of((SV *)a[0], true)))); }
static void ioh_opened(VM *v, Obj **a, int n, int c) {
    IO *io = io_of((SV *)a[0], false);
    PUSH(bool_sv(io && (io->f || io->mem || io->memsv)));
}
static void ioh_fileno(VM *v, Obj **a, int n, int c) {
    IO *io = io_of((SV *)a[0], true);
    PUSH(io->f ? sv_iv(fileno(io->f)) : sv_new());
}
static void ioh_eof(VM *v, Obj **a, int n, int c) { PUSH(bool_sv(io_eof(io_of((SV *)a[0], true)))); }
static void ioh_binmode(VM *v, Obj **a, int n, int c) { PUSH(bool_sv(true)); }
static void ioh_getline(VM *v, Obj **a, int n, int c) {
    IO *io = io_of((SV *)a[0], true);
    SV *l = io_readline(io);
    PUSH(l ? l : sv_new());
}
static void ioh_getlines(VM *v, Obj **a, int n, int c) {
    IO *io = io_of((SV *)a[0], true);
    SV *l;
    while ((l = io_readline(io))) PUSH(l);
}

// IO::File->new($name, $mode)
static void iof_new(VM *v, Obj **a, int n, int c) {
    SV *target = sv_new();
    if (n < 2) {
        IO *io = io_new();
        sv_set_rv(target, (Obj *)io);
        DEC(io);
        PUSH(target);
        return;
    }
    SV *args[2];
    int na = 0;
    if (n > 2) {
        SV *m = (SV *)a[2];
        const char *ms = sv_str(m, NULL);
        const char *mode = !strcmp(ms, "r") ? "<" : !strcmp(ms, "w") ? ">" : !strcmp(ms, "a") ? ">>" : !strcmp(ms, "r+") ? "+<" : ms;
        args[0] = sv_pv(mode);
        args[1] = sv_copy((SV *)a[1]);
        na = 2;
    } else {
        args[0] = sv_copy((SV *)a[1]);
        na = 1;
    }
    bool ok = do_open(target, args, na);
    for (int i = 0; i < na; i++) DEC(args[i]);
    if (!ok) {
        DEC(target);
        PUSH(sv_new());
        return;
    }
    if ((target->f & F_ROK)) target->rv->blessed = intern("IO::File");
    PUSH(target);
}

// --- utf8:: and misc ---------------------------------------------------------

static void utf8_true(VM *v, Obj **a, int n, int c) { PUSH(bool_sv(true)); }
static void utf8_is(VM *v, Obj **a, int n, int c) {
    size_t l;
    const char *p = n ? sv_str((SV *)a[0], &l) : (l = 0, "");
    bool hi = false;
    for (size_t i = 0; i < l; i++)
        if ((unsigned char)p[i] >= 0x80) hi = true;
    PUSH(bool_sv(hi));
}

// --- modules written in Perl -------------------------------------------------

static const char *perl_modules[][2] = {
    {"Getopt/Long.pm",
     "package Getopt::Long;\n"
     "our @ISA = ('Exporter'); our @EXPORT = ('GetOptions'); our @EXPORT_OK = ('GetOptionsFromArray');\n"
     "our $VERSION = '2.57';\n"
     "sub Configure { 1 }\n"
     "sub GetOptions { my @a = @_; return GetOptionsFromArray(\\@ARGV, @a) }\n"
     "sub GetOptionsFromArray {\n"
     "  my ($argv, @spec) = @_;\n"
     "  my $hash; $hash = shift @spec if @spec && ref $spec[0] eq 'HASH';\n"
     "  my (@opts, %by);\n"
     "  while (@spec) {\n"
     "    my $s = shift @spec;\n"
     "    my $dest = (@spec && ref $spec[0]) ? shift @spec : undef;\n"
     "    my ($names, $type) = $s =~ /^([\\w|?-]+)(.*)$/ or die \"Error in option spec: \\\"$s\\\"\\n\";\n"
     "    my @n = split /\\|/, $names;\n"
     "    my $o = { name => $n[0], type => $type, dest => $dest };\n"
     "    $o->{list} = 1 if $type =~ /\\@$/ || (defined $dest && ref $dest eq 'ARRAY');\n"
     "    $o->{hashv} = 1 if $type =~ /%$/ || (defined $dest && ref $dest eq 'HASH');\n"
     "    $o->{arg} = $type =~ /^=/ ? 2 : $type =~ /^:/ ? 1 : 0;\n"
     "    $o->{neg} = 1 if $type eq '!';\n"
     "    $o->{incr} = 1 if $type eq '+';\n"
     "    $o->{num} = $type =~ /^[=:][if]/ ? substr($type, 1, 1) : '';\n"
     "    push @opts, $o; $by{$_} = $o for @n;\n"
     "  }\n"
     "  my ($ok, @rest) = (1);\n"
     "  while (@$argv) {\n"
     "    my $a = shift @$argv;\n"
     "    if ($a eq '--') { push @rest, @$argv; @$argv = (); last }\n"
     "    if ($a !~ /^--?[^-]/ ) { push @rest, $a; next }\n"
     "    (my $name = $a) =~ s/^--?//;\n"
     "    my $val; ($name, $val) = ($1, $2) if $name =~ /^([^=]+)=(.*)$/s;\n"
     "    my $o = $by{$name}; my $neg = 0;\n"
     "    if (!$o && $name =~ /^no-?(.+)$/ && $by{$1} && $by{$1}{neg}) { $o = $by{$1}; $neg = 1 }\n"
     "    if (!$o) { my @m = grep { index($_, $name) == 0 } sort keys %by; my %u = map { ($by{$_} => 1) } @m; $o = $by{$m[0]} if keys %u == 1 }\n"
     "    if (!$o) { warn \"Unknown option: $name\\n\"; $ok = 0; next }\n"
     "    if ($o->{arg}) {\n"
     "      if (!defined $val) {\n"
     "        if (@$argv && ($o->{arg} == 2 || $argv->[0] !~ /^-./)) { $val = shift @$argv }\n"
     "        elsif ($o->{arg} == 2) { warn \"Option $name requires an argument\\n\"; $ok = 0; next }\n"
     "        else { $val = $o->{num} ? 0 : '' }\n"
     "      }\n"
     "      if ($o->{num} eq 'i' && $val !~ /^[-+]?\\d+$/) { warn \"Value \\\"$val\\\" invalid for option $name (number expected)\\n\"; $ok = 0; next }\n"
     "      if ($o->{num} eq 'f' && $val !~ /^[-+]?(\\d+\\.?\\d*|\\.\\d+)([eE][-+]?\\d+)?$/) { warn \"Value \\\"$val\\\" invalid for option $name (real number expected)\\n\"; $ok = 0; next }\n"
     "    } elsif ($o->{incr}) { $val = undef } else { $val = $neg ? 0 : 1 }\n"
     "    _store($o, $hash, $val);\n"
     "  }\n"
     "  @$argv = @rest;\n"
     "  return $ok;\n"
     "}\n"
     "sub _store {\n"
     "  my ($o, $hash, $val) = @_;\n"
     "  my $d = $o->{dest};\n"
     "  if (!defined $d) {\n"
     "    if ($hash) {\n"
     "      if ($o->{incr}) { $hash->{$o->{name}}++ }\n"
     "      elsif ($o->{list}) { push @{$hash->{$o->{name}}}, $val }\n"
     "      elsif ($o->{hashv}) { my ($k, $v) = split /=/, $val, 2; $hash->{$o->{name}}{$k} = $v // 1 }\n"
     "      else { $hash->{$o->{name}} = $val }\n"
     "      return;\n"
     "    }\n"
     "    no strict 'refs'; my $n = $o->{name}; $n =~ s/\\W/_/g; $d = \\${\"main::opt_$n\"};\n"
     "  }\n"
     "  if (ref $d eq 'CODE') { $d->($o->{name}, $val) }\n"
     "  elsif (ref $d eq 'ARRAY') { push @$d, $val }\n"
     "  elsif (ref $d eq 'HASH') { my ($k, $v) = split /=/, $val, 2; $d->{$k} = $v // 1 }\n"
     "  elsif ($o->{incr}) { $$d++ }\n"
     "  elsif ($o->{list}) { push @{$$d}, $val }\n"
     "  elsif ($o->{hashv}) { my ($k, $v) = split /=/, $val, 2; $$d->{$k} = $v // 1 }\n"
     "  else { $$d = $val }\n"
     "}\n"
     "1;\n"},
    {"Term/ANSIColor.pm",
     "package Term::ANSIColor;\n"
     "our @ISA = ('Exporter'); our @EXPORT = qw(color colored); our @EXPORT_OK = qw(colorstrip uncolor);\n"
     "my %c = (clear => 0, reset => 0, bold => 1, dark => 2, faint => 2, italic => 3, underline => 4, underscore => 4,\n"
     "  blink => 5, reverse => 7, concealed => 8, black => 30, red => 31, green => 32, yellow => 33, blue => 34,\n"
     "  magenta => 35, cyan => 36, white => 37, on_black => 40, on_red => 41, on_green => 42, on_yellow => 43,\n"
     "  on_blue => 44, on_magenta => 45, on_cyan => 46, on_white => 47, bright_black => 90, bright_red => 91,\n"
     "  bright_green => 92, bright_yellow => 93, bright_blue => 94, bright_magenta => 95, bright_cyan => 96, bright_white => 97);\n"
     "sub color { my @a = map { split ' ', lc } @_; my @codes;\n"
     "  for (@a) { if (exists $c{$_}) { push @codes, $c{$_} } elsif (/^(on_)?(?:ansi|rgb)?(\\d+)$/) { push @codes, ($1 ? '48;5;' : '38;5;') . $2 } else { die \"Invalid attribute name $_\\n\" } }\n"
     "  return @codes ? \"\\e[\" . join(';', @codes) . 'm' : '' }\n"
     "sub colored { my ($t, @c); if (ref $_[0] eq 'ARRAY') { my $r = shift; @c = @$r; $t = join '', @_ } else { $t = shift; @c = @_ }\n"
     "  return $t unless @c; return color(@c) . $t . \"\\e[0m\" }\n"
     "sub colorstrip { my @r = map { (my $x = $_) =~ s/\\e\\[[\\d;]*m//g; $x } @_; return wantarray ? @r : join '', @r }\n"
     "sub uncolor { my @r; for my $s (@_) { (my $x = $s) =~ s/^\\e\\[//; $x =~ s/m$//; for my $n (split /;/, $x) { my ($k) = grep { $c{$_} eq $n } sort keys %c; push @r, $k if defined $k } } @r }\n"
     "1;\n"},
    {"File/Spec.pm",
     "package File::Spec;\n"
     "sub catfile { my $c = shift; my @p = grep { defined && length } @_; my $r = join '/', @p; $r =~ s{/+}{/}g; $r }\n"
     "sub catdir { my $c = shift; my $r = join '/', @_; $r =~ s{/+}{/}g; $r =~ s{(.)/$}{$1}; $r }\n"
     "sub curdir { '.' } sub updir { '..' } sub rootdir { '/' } sub devnull { '/dev/null' } sub tmpdir { $ENV{TMPDIR} // '/tmp' }\n"
     "sub splitdir { my ($c, $d) = @_; split m{/}, $d, -1 }\n"
     "sub splitpath { my ($c, $p) = @_; my ($d, $f) = $p =~ m{^(.*/)?([^/]*)$}s; ('', $d // '', $f) }\n"
     "sub catpath { my ($c, $v, $d, $f) = @_; $d = \"$d/\" if length $d && $d !~ m{/$}; \"$d$f\" }\n"
     "sub file_name_is_absolute { $_[1] =~ m{^/} }\n"
     "sub rel2abs { my ($c, $p, $b) = @_; return $p if $p =~ m{^/}; require Cwd; $b //= Cwd::getcwd(); $c->catfile($b, $p) }\n"
     "sub abs2rel { my ($c, $p, $b) = @_; require Cwd; $b //= Cwd::getcwd(); $b =~ s{/?$}{/}; $p =~ s/^\\Q$b\\E//; $p }\n"
     "sub canonpath { my ($c, $p) = @_; $p =~ s{/+}{/}g; $p =~ s{(/\\.)+(/|$)}{/}g; $p =~ s{(.)/$}{$1}; $p }\n"
     "sub no_upwards { my $c = shift; grep { $_ ne '.' && $_ ne '..' } @_ }\n"
     "package File::Spec::Functions;\n"
     "our @ISA = ('Exporter'); our @EXPORT = qw(catfile catdir curdir updir rootdir canonpath file_name_is_absolute);\n"
     "our @EXPORT_OK = qw(splitdir splitpath catpath rel2abs abs2rel tmpdir devnull no_upwards);\n"
     "for my $f (@EXPORT, @EXPORT_OK) { no strict 'refs'; *{$f} = sub { File::Spec->$f(@_) } }\n"
     "1;\n"},
    {"File/Path.pm",
     "package File::Path;\n"
     "our @ISA = ('Exporter'); our @EXPORT = qw(mkpath rmtree); our @EXPORT_OK = qw(make_path remove_tree);\n"
     "sub make_path { my @p = grep { !ref } @_; my @made;\n"
     "  for my $p (@p) { my $cur = $p =~ m{^/} ? '' : '.'; for my $part (grep { length } split m{/}, $p) { $cur = $cur eq '' ? \"/$part\" : \"$cur/$part\"; next if -d $cur; mkdir $cur or do { warn \"mkdir $cur: $!\\n\"; last }; push @made, $cur } }\n"
     "  @made }\n"
     "sub mkpath { my $p = shift; make_path(ref $p ? @$p : $p) }\n"
     "sub remove_tree { my $n = 0; for my $p (grep { !ref } @_) { $n += _rm($p) } $n }\n"
     "sub _rm { my $p = shift; my $n = 0; if (-d $p && !-l $p) { opendir my $d, $p or return 0; my @e = grep { $_ ne '.' && $_ ne '..' } readdir $d; closedir $d; $n += _rm(\"$p/$_\") for @e; rmdir $p and $n++ } else { unlink $p and $n++ } $n }\n"
     "sub rmtree { my $p = shift; remove_tree(ref $p ? @$p : $p) }\n"
     "1;\n"},
    {"File/Copy.pm",
     "package File::Copy;\n"
     "our @ISA = ('Exporter'); our @EXPORT = qw(copy move); our @EXPORT_OK = qw(cp mv);\n"
     "sub copy { my ($f, $t) = @_; $t .= '/' . (split m{/}, $f)[-1] if -d $t;\n"
     "  open my $in, '<', $f or return 0; open my $out, '>', $t or return 0; binmode $in; binmode $out;\n"
     "  my $buf; while (read($in, $buf, 65536)) { print $out $buf or return 0 } close $in; close $out or return 0; 1 }\n"
     "sub move { my ($f, $t) = @_; $t .= '/' . (split m{/}, $f)[-1] if -d $t; return 1 if rename $f, $t; copy($f, $t) or return 0; unlink $f; 1 }\n"
     "*cp = \\&copy; *mv = \\&move;\n"
     "1;\n"},
    {"Text/Wrap.pm",
     "package Text::Wrap;\n"
     "our @ISA = ('Exporter'); our @EXPORT = qw(wrap fill); our @EXPORT_OK = qw($columns $huge);\n"
     "our $columns = 76; our $huge = 'wrap'; our $separator = \"\\n\";\n"
     "sub wrap { my ($ip, $xp, @t) = @_; my $text = join ' ', @t; my @w = split /\\s+/, $text; shift @w if @w && $w[0] eq '';\n"
     "  my ($out, $line) = ('', $ip); my $first = 1;\n"
     "  for my $w (@w) { my $pre = $first ? $ip : $xp;\n"
     "    if ($line ne $pre && length($line) + 1 + length($w) > $columns - 1) { $out .= $line . $separator; $line = $xp . $w; $first = 0 }\n"
     "    else { $line .= ($line eq $pre ? '' : ' ') . $w } }\n"
     "  $out . $line }\n"
     "sub fill { my ($ip, $xp, @raw) = @_; join \"\\n\\n\", map { wrap($ip, $xp, $_) } split /\\n\\s*\\n/, join ' ', @raw }\n"
     "1;\n"},
    {"constant.pm", "package constant; 1;\n"},
};

// --- registration of the built-in modules ------------------------------------

static void register_list_util(void) {
    def_fn("List::Util::sum", lu_sum);
    def_fn("List::Util::sum0", lu_sum0);
    def_fn("List::Util::product", lu_product);
    def_fn("List::Util::min", lu_min);
    def_fn("List::Util::max", lu_max);
    def_fn("List::Util::minstr", lu_minstr);
    def_fn("List::Util::maxstr", lu_maxstr);
    def_block_fn("List::Util::first", lu_first);
    def_block_fn("List::Util::any", lu_any);
    def_block_fn("List::Util::all", lu_all);
    def_block_fn("List::Util::none", lu_none);
    def_block_fn("List::Util::notall", lu_notall);
    def_block_fn("List::Util::reduce", lu_reduce);
    def_block_fn("List::Util::reductions", lu_reductions);
    def_block_fn("List::Util::pairmap", lu_pairmap);
    def_block_fn("List::Util::pairgrep", lu_pairgrep);
    def_fn("List::Util::shuffle", lu_shuffle);
    def_fn("List::Util::uniq", lu_uniq);
    def_fn("List::Util::uniqstr", lu_uniq);
    def_fn("List::Util::uniqnum", lu_uniqnum);
    def_fn("List::Util::uniqint", lu_uniqnum);
    def_fn("List::Util::pairs", lu_pairs);
    def_fn("List::Util::pairkeys", lu_pairkeys);
    def_fn("List::Util::pairvalues", lu_pairvalues);
    def_fn("List::Util::head", lu_head);
    def_fn("List::Util::tail", lu_tail);
    set_list("List::Util::EXPORT_OK", "sum sum0 product min max minstr maxstr first any all none notall reduce reductions "
                                      "pairmap pairgrep shuffle uniq uniqstr uniqnum uniqint pairs pairkeys pairvalues head tail");
    set_list("List::Util::ISA", "Exporter");
    sv_set_pv(global_sv("List::Util::VERSION"), "1.63");
}

static void register_scalar_util(void) {
    def_fn("Scalar::Util::blessed", su_blessed);
    def_fn("Scalar::Util::reftype", su_reftype);
    def_fn("Scalar::Util::refaddr", su_refaddr);
    def_fn("Scalar::Util::looks_like_number", su_lln);
    def_fn("Scalar::Util::dualvar", su_dualvar);
    def_fn("Scalar::Util::weaken", su_noop);
    def_fn("Scalar::Util::unweaken", su_noop);
    def_fn("Scalar::Util::readonly", su_readonly);
    def_fn("Scalar::Util::openhandle", su_openhandle);
    set_list("Scalar::Util::EXPORT_OK", "blessed reftype refaddr looks_like_number dualvar weaken unweaken readonly openhandle");
    set_list("Scalar::Util::ISA", "Exporter");
}

static void px_const(const char *name, double v) {
    AV *a = av_new();
    av_push(a, sv_num(v));
    make_constant("POSIX", name, a, false);
    DEC(a);
}

static void register_posix(void) {
    def_fn("POSIX::floor", px_floor);
    def_fn("POSIX::ceil", px_ceil);
    def_fn("POSIX::round", px_round);
    def_fn("POSIX::trunc", px_trunc);
    def_fn("POSIX::fmod", px_fmod);
    def_fn("POSIX::pow", px_pow);
    def_fn("POSIX::tan", px_tan);
    def_fn("POSIX::log10", px_log10);
    def_fn("POSIX::log2", px_log2);
    def_fn("POSIX::strftime", px_strftime);
    def_fn("POSIX::mktime", px_mktime);
    def_fn("POSIX::isatty", px_isatty);
    def_fn("POSIX::_exit", px_exit);
    def_fn("POSIX::getpid", px_getpid);
    def_fn("POSIX::strtol", px_strtol);
    px_const("INT_MAX", INT_MAX);
    px_const("INT_MIN", INT_MIN);
    px_const("UINT_MAX", UINT_MAX);
    px_const("LONG_MAX", (double)LONG_MAX);
    px_const("LONG_MIN", (double)LONG_MIN);
    px_const("DBL_MAX", 1.7976931348623157e308);
    px_const("DBL_MIN", 2.2250738585072014e-308);
    px_const("FLT_MAX", 3.40282347e38);
    px_const("EXIT_SUCCESS", 0);
    px_const("EXIT_FAILURE", 1);
    px_const("CHAR_BIT", 8);
    // INT_MAX etc. must be integers
    GV *g = gv_fetchs("POSIX::LONG_MAX");
    AV *a = (AV *)g->cv->constval->rv;
    sv_set_iv(a->a[a->off], LONG_MAX);
    g = gv_fetchs("POSIX::LONG_MIN");
    a = (AV *)g->cv->constval->rv;
    sv_set_iv(a->a[a->off], LONG_MIN);
    set_list("POSIX::EXPORT", "floor ceil fmod pow strftime mktime isatty INT_MAX INT_MIN UINT_MAX LONG_MAX LONG_MIN "
                              "DBL_MAX DBL_MIN FLT_MAX EXIT_SUCCESS EXIT_FAILURE CHAR_BIT tan log10 strtol");
    set_list("POSIX::EXPORT_OK", "round trunc log2 _exit getpid");
    set_list("POSIX::ISA", "Exporter");
}

static void register_builtin_modules(void) {
    def_fn("Exporter::import", exporter_import);
    def_fn("UNIVERSAL::isa", u_isa);
    def_fn("UNIVERSAL::can", u_can);
    def_fn("UNIVERSAL::DOES", u_isa);
    def_fn("UNIVERSAL::VERSION", u_version);
    def_fn("IO::Handle::autoflush", ioh_autoflush);
    def_fn("IO::Handle::print", ioh_print);
    def_fn("IO::Handle::say", ioh_say);
    def_fn("IO::Handle::printf", ioh_printf);
    def_fn("IO::Handle::flush", ioh_flush);
    def_fn("IO::Handle::close", ioh_close);
    def_fn("IO::Handle::opened", ioh_opened);
    def_fn("IO::Handle::fileno", ioh_fileno);
    def_fn("IO::Handle::eof", ioh_eof);
    def_fn("IO::Handle::binmode", ioh_binmode);
    def_fn("IO::Handle::getline", ioh_getline);
    def_fn("IO::Handle::getlines", ioh_getlines);
    def_fn("IO::File::new", iof_new);
    set_list("IO::File::ISA", "IO::Handle");
    def_fn("utf8::encode", su_noop);
    def_fn("utf8::decode", utf8_true);
    def_fn("utf8::upgrade", su_noop);
    def_fn("utf8::downgrade", utf8_true);
    def_fn("utf8::is_utf8", utf8_is);
    // these are loaded already in every perl
    HV *inc_hv = global_hv("main::INC");
    hv_stores(inc_hv, "Exporter.pm", sv_pv("(built in)"));
    hv_stores(inc_hv, "UNIVERSAL.pm", sv_pv("(built in)"));
    hv_stores(inc_hv, "IO/Handle.pm", sv_pv("(built in)"));
    hv_stores(inc_hv, "IO/File.pm", sv_pv("(built in)"));
}

// require of a module built into perl: defines it; false if there is none
static bool builtin_module(const char *rel) {
    static const char *pragmas[] = {"strict.pm", "warnings.pm", "utf8.pm", "feature.pm", "integer.pm", "vars.pm",
                                    "diagnostics.pm", "bytes.pm", "less.pm", "sort.pm", "open.pm", "locale.pm", "re.pm",
                                    "subs.pm", "autodie.pm", "version.pm", "mro.pm", "experimental.pm", "lib.pm",
                                    "overload.pm", "parent.pm", "base.pm", "fields.pm", "Config.pm", "Encode.pm",
                                    "FindBin.pm", "English.pm", "Symbol.pm", "SelectSaver.pm", "warnings/register.pm",
                                    "bigint.pm", "bignum.pm", "threads.pm", "Fcntl.pm", "Errno.pm", "Tie/Hash.pm", NULL};
    for (int i = 0; pragmas[i]; i++)
        if (!strcmp(rel, pragmas[i])) return true;
    if (!strcmp(rel, "List/Util.pm")) {
        register_list_util();
        return true;
    }
    if (!strcmp(rel, "Scalar/Util.pm")) {
        register_scalar_util();
        return true;
    }
    if (!strcmp(rel, "POSIX.pm")) {
        register_posix();
        return true;
    }
    if (!strcmp(rel, "Data/Dumper.pm")) {
        def_fn("Data::Dumper::Dumper", dd_Dumper);
        def_fn("Data::Dumper::Dump", dd_Dump);
        set_list("Data::Dumper::EXPORT", "Dumper");
        set_list("Data::Dumper::ISA", "Exporter");
        if (!gv_fetchs("Data::Dumper::Indent")->sv) sv_set_iv(global_sv("Data::Dumper::Indent"), 2);
        return true;
    }
    if (!strcmp(rel, "Carp.pm")) {
        def_fn("Carp::croak", carp_croak);
        def_fn("Carp::confess", carp_confess);
        def_fn("Carp::carp", carp_carp);
        def_fn("Carp::cluck", carp_cluck);
        set_list("Carp::EXPORT", "croak carp confess");
        set_list("Carp::EXPORT_OK", "cluck");
        set_list("Carp::ISA", "Exporter");
        return true;
    }
    if (!strcmp(rel, "Cwd.pm")) {
        def_fn("Cwd::getcwd", cwd_getcwd);
        def_fn("Cwd::cwd", cwd_getcwd);
        def_fn("Cwd::abs_path", cwd_abs_path);
        def_fn("Cwd::realpath", cwd_abs_path);
        set_list("Cwd::EXPORT", "getcwd cwd");
        set_list("Cwd::EXPORT_OK", "abs_path realpath");
        set_list("Cwd::ISA", "Exporter");
        return true;
    }
    if (!strcmp(rel, "File/Basename.pm")) {
        def_fn("File::Basename::basename", fb_basename);
        def_fn("File::Basename::dirname", fb_dirname);
        def_fn("File::Basename::fileparse", fb_fileparse);
        set_list("File::Basename::EXPORT", "basename dirname fileparse");
        set_list("File::Basename::ISA", "Exporter");
        return true;
    }
    if (!strcmp(rel, "Time/HiRes.pm")) {
        def_fn("Time::HiRes::time", th_time);
        def_fn("Time::HiRes::sleep", th_sleep);
        def_fn("Time::HiRes::usleep", th_usleep);
        def_fn("Time::HiRes::gettimeofday", th_gettimeofday);
        def_fn("Time::HiRes::tv_interval", th_tv_interval);
        set_list("Time::HiRes::EXPORT_OK", "time sleep usleep gettimeofday tv_interval");
        set_list("Time::HiRes::ISA", "Exporter");
        return true;
    }
    if (!strcmp(rel, "Time/Local.pm")) {
        def_fn("Time::Local::timegm", tl_timegm);
        def_fn("Time::Local::timelocal", tl_timelocal);
        def_fn("Time::Local::timegm_modern", tl_timegm);
        def_fn("Time::Local::timelocal_modern", tl_timelocal);
        set_list("Time::Local::EXPORT", "timegm timelocal");
        set_list("Time::Local::EXPORT_OK", "timegm_modern timelocal_modern");
        set_list("Time::Local::ISA", "Exporter");
        return true;
    }
    if (!strcmp(rel, "Storable.pm")) {
        def_fn("Storable::dclone", st_dclone);
        set_list("Storable::EXPORT_OK", "dclone");
        set_list("Storable::ISA", "Exporter");
        return true;
    }
    for (size_t i = 0; i < sizeof perl_modules / sizeof perl_modules[0]; i++)
        if (!strcmp(rel, perl_modules[i][0])) {
            hv_stores(global_hv("main::INC"), rel, sv_pv("(built in)"));
            const char *src = perl_modules[i][1];
            char file[256];
            snprintf(file, sizeof file, "(built in)/%s", rel);
            Proto *p = compile_source(src, strlen(src), intern(file), "main", true, NULL, NULL);
            const char *saved = import_pkg;
            int saved_base = import_base;
            import_pkg = NULL;
            import_base = -1;
            SV *r = run_main(p, CTX_SCALAR);
            import_pkg = saved;
            import_base = saved_base;
            DEC(r);
            return true;
        }
    return false;
}

// --- use ---------------------------------------------------------------------

static void push_isa(const char *pkg, const char *parent) {
    char full[512];
    snprintf(full, sizeof full, "%s::ISA", pkg);
    AV *isa = global_av(full);
    if (list_has(isa, parent)) return;
    av_push(isa, sv_pv(parent));
}

static void do_use(Parser *P, Node *st, int line) {
    const char *name = st->s;
    const char *saved_file = cur_file;
    cur_file = P->file;
    if (!strcmp(name, "strict") || !strcmp(name, "warnings") || !strcmp(name, "utf8") || !strcmp(name, "feature") ||
        !strcmp(name, "integer") || !strcmp(name, "diagnostics") || !strcmp(name, "bytes") || !strcmp(name, "less") ||
        !strcmp(name, "sort") || !strcmp(name, "open") || !strcmp(name, "locale") || !strcmp(name, "re") ||
        !strcmp(name, "subs") || !strcmp(name, "autodie") || !strcmp(name, "version") || !strcmp(name, "mro") ||
        !strcmp(name, "experimental") || !strcmp(name, "fields") || !strcmp(name, "bigint") || !strcmp(name, "bignum") ||
        !strcmp(name, "threads") || !strcmp(name, "warnings::register")) {
        cur_file = saved_file;
        return;
    }
    if (!strcmp(name, "vars")) {
        AV *v = eval_list_at_parse(P, st->a, line);
        for (size_t i = 0; i < v->len; i++) {
            const char *s = sv_str(v->a[v->off + i], NULL);
            if (s[0] == '$' || s[0] == '@' || s[0] == '%') {
                GV *g = gv_fetch(P->pkg, s + 1, strlen(s + 1), true);
                if (s[0] == '$') gv_sv(g);
                else if (s[0] == '@') gv_av(g);
                else gv_hv(g);
            }
        }
        DEC(v);
        cur_file = saved_file;
        return;
    }
    if (!strcmp(name, "lib")) {
        AV *v = eval_list_at_parse(P, st->a, line);
        AV *inc_av = global_av("main::INC");
        SV **items = xmalloc((v->len + 1) * sizeof(SV *));
        for (size_t i = 0; i < v->len; i++) items[i] = sv_copy(v->a[v->off + i]);
        av_unshift(inc_av, items, v->len);
        free(items);
        DEC(v);
        cur_file = saved_file;
        return;
    }
    if (!strcmp(name, "constant")) {
        if (st->a) define_constants(P, st->a, line);
        cur_file = saved_file;
        return;
    }
    if (!strcmp(name, "parent") || !strcmp(name, "base")) {
        AV *v = eval_list_at_parse(P, st->a, line);
        bool norequire = false;
        for (size_t i = 0; i < v->len; i++) {
            const char *s = sv_str(v->a[v->off + i], NULL);
            if (!strcmp(s, "-norequire")) {
                norequire = true;
                continue;
            }
            const char *cls = intern(s);
            if (!norequire && !(name[0] == 'b' && pkg_exists(cls))) {
                SV *m = sv_pv(cls);
                SV *r = do_require(m, 1);
                DEC(r);
                DEC(m);
            }
            push_isa(P->pkg, cls);
        }
        DEC(v);
        cur_file = saved_file;
        return;
    }
    if (!strcmp(name, "overload")) {
        AV *v = eval_list_at_parse(P, st->a, line);
        char full[512];
        snprintf(full, sizeof full, "%s::((", P->pkg);
        HV *h = global_hv(full);
        for (size_t i = 0; i + 1 < v->len; i += 2) {
            size_t kl;
            const char *k = sv_str(v->a[v->off + i], &kl);
            hv_store(h, k, kl, sv_copy(v->a[v->off + i + 1]));
        }
        any_overload = true;
        DEC(v);
        cur_file = saved_file;
        return;
    }
    // a module: require it, then call its import
    SV *m = sv_pv(name);
    SV *r = do_require(m, 1);
    DEC(r);
    bool no_import = st->a && st->a->t == N_LIST && st->a->nk == 0;
    if (!no_import) {
        AV *args = eval_list_at_parse(P, st->a, line);
        CV *imp = find_method(intern(name), "import");
        if (imp) {
            SV **items = xmalloc(sizeof(SV *));
            items[0] = sv_pv(name);
            av_unshift(args, items, 1);
            free(items);
            const char *saved = import_pkg;
            int saved_base = import_base;
            import_pkg = P->pkg;
            import_base = vm.nframe;
            pushmark();
            call_cv(imp, args, CTX_VOID, false);
            import_pkg = saved;
            import_base = saved_base;
        } else
            DEC(args);
    }
    DEC(m);
    cur_file = saved_file;
}
