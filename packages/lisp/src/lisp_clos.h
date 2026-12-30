// lisp_clos.h: classes, instances, generic functions, conditions and types.

static V C_T, C_STANDARD_OBJECT, C_STRUCTURE_OBJECT, C_CONDITION, C_NUMBER, C_INTEGER, C_FIXNUM,
    C_BIGNUM, C_RATIO, C_FLOAT, C_CHARACTER, C_SYMBOL, C_KEYWORD, C_NULL, C_LIST, C_CONS, C_VECTOR,
    C_SIMPLE_VECTOR, C_STRING, C_ARRAY, C_HASH, C_FUNCTION, C_GENERIC, C_STREAM, C_STRING_STREAM,
    C_FILE_STREAM, C_CLASS, C_STANDARD_CLASS, C_BUILTIN_CLASS, C_STRUCTURE_CLASS, C_SEQUENCE;
static V GF_PRINT_OBJECT, GF_INIT_INSTANCE;

static V find_class(V name, bool err) {
    if (IS_PTR(name) && name->type == T_CLASS) return name;
    if (SYMBOLP(name) && SYM(name)->cls != NIL) return SYM(name)->cls;
    if (err) lerror("there is no class named ~S", name);
    return NIL;
}

static bool memq(V x, V l) {
    for (; CONSP(l); l = CDR(l))
        if (CAR(l) == x) return true;
    return false;
}

static V nreverse_list(V l) {
    V r = NIL;
    while (CONSP(l)) {
        V next = CDR(l);
        CDR(l) = r;
        r = l;
        l = next;
    }
    return r;
}

// C3 linearization of the class's superclasses.
static V compute_cpl(V cls) {
    V supers = cls->u.cls->supers;
    // seqs: the CPLs of the supers, then the list of supers
    V seqs = NIL;
    for (V s = supers; s != NIL; s = CDR(s)) {
        V copy = NIL;
        for (V c = CAR(s)->u.cls->cpl; c != NIL; c = CDR(c)) copy = cons(CAR(c), copy);
        seqs = cons(nreverse_list(copy), seqs);
    }
    V sc = NIL;
    for (V s = supers; s != NIL; s = CDR(s)) sc = cons(CAR(s), sc);
    seqs = cons(nreverse_list(sc), seqs);
    seqs = nreverse_list(seqs);
    V result = cons(cls, NIL), tail = result;
    for (;;) {
        // drop empty sequences
        bool any = false;
        for (V s = seqs; s != NIL; s = CDR(s))
            if (CAR(s) != NIL) any = true;
        if (!any) break;
        V cand = NIL;
        for (V s = seqs; s != NIL && cand == NIL; s = CDR(s)) {
            if (CAR(s) == NIL) continue;
            V c = CAR(CAR(s));
            bool in_tail = false;
            for (V t = seqs; t != NIL; t = CDR(t))
                if (CAR(t) != NIL && memq(c, CDR(CAR(t)))) { in_tail = true; break; }
            if (!in_tail) cand = c;
        }
        if (cand == NIL) lerror("inconsistent class precedence for ~S", cls->u.cls->name);
        CDR(tail) = cons(cand, NIL);
        tail = CDR(tail);
        for (V s = seqs; s != NIL; s = CDR(s))
            if (CAR(s) != NIL && CAR(CAR(s)) == cand) CAR(s) = CDR(CAR(s));
    }
    return result;
}

static V slotdef_named(V slots, V name) {
    for (; slots != NIL; slots = CDR(slots))
        if (CAR(slots)->u.vec.items[SD_NAME] == name) return CAR(slots);
    return NULL;
}

static void finalize_class(V cls) {
    Class *c = cls->u.cls;
    c->cpl = compute_cpl(cls);
    // effective slots: most general class first, so that structure
    // :include keeps the parent's slots at the same positions
    V slots = NIL;
    V rcpl = NIL;
    for (V l = c->cpl; l != NIL; l = CDR(l)) rcpl = cons(CAR(l), rcpl);
    for (V l = rcpl; l != NIL; l = CDR(l)) {
        for (V d = CAR(l)->u.cls->dslots; d != NIL; d = CDR(d)) {
            V sd = CAR(d);
            V existing = slotdef_named(slots, sd->u.vec.items[SD_NAME]);
            if (existing) {
                // a more specific definition: merge initargs, replace initform
                V *e = existing->u.vec.items, *n = sd->u.vec.items;
                for (V ia = n[SD_INITARGS]; ia != NIL; ia = CDR(ia))
                    if (!memq(CAR(ia), e[SD_INITARGS])) e[SD_INITARGS] = cons(CAR(ia), e[SD_INITARGS]);
                if (n[SD_INITFN] != NIL) e[SD_INITFN] = n[SD_INITFN];
                if (n[SD_ALLOC] != NIL) { e[SD_ALLOC] = n[SD_ALLOC]; e[SD_SHARED] = n[SD_SHARED]; }
            } else {
                V copy = make_vector(SD_SIZE, NIL);
                memcpy(copy->u.vec.items, sd->u.vec.items, SD_SIZE * sizeof(V));
                slots = cons(copy, slots);
            }
        }
    }
    c->slots = nreverse_list(slots);
    // default initargs: inherited, most specific wins
    V inits = NIL;
    for (V l = c->cpl; l != NIL; l = CDR(l)) {
        V di = CAR(l) == cls ? c->initargs : CAR(l)->u.cls->initargs;
        (void)di;
    }
    (void)inits;
}

static V make_class(V name, V supers, int kind, V dslots) {
    V cls = alloc(T_CLASS);
    Class *c = xmalloc(sizeof *c);
    memset(c, 0, sizeof *c);
    c->name = name;
    c->supers = supers;
    c->dslots = dslots;
    c->report = NIL;
    c->initargs = NIL;
    c->subclasses = NIL;
    c->cpl = NIL;
    c->slots = NIL;
    c->kind = kind;
    cls->u.cls = c;
    for (V s = supers; s != NIL; s = CDR(s)) CAR(s)->u.cls->subclasses = cons(cls, CAR(s)->u.cls->subclasses);
    finalize_class(cls);
    if (SYMBOLP(name) && name != NIL) SYM(name)->cls = cls;
    return cls;
}

static V builtin_class(const char *name, int nsup, ...) {
    va_list ap;
    va_start(ap, nsup);
    V supers = NIL;
    V tmp[8];
    for (int i = 0; i < nsup; i++) tmp[i] = va_arg(ap, V);
    va_end(ap);
    for (int i = nsup - 1; i >= 0; i--) supers = cons(tmp[i], supers);
    return make_class(intern(name), supers, CK_BUILTIN, NIL);
}

static V make_slotdef(V name, V initargs, V initfn) {
    V sd = make_vector(SD_SIZE, NIL);
    sd->u.vec.items[SD_NAME] = name;
    sd->u.vec.items[SD_INITARGS] = initargs;
    sd->u.vec.items[SD_INITFN] = initfn;
    return sd;
}

// A condition class whose slots each have an initarg of the same name.
static V condition_class(const char *name, V supers, const char *slots) {
    V dslots = NIL;
    char buf[64];
    while (slots && *slots) {
        const char *sp = strchr(slots, ' ');
        size_t n = sp ? (size_t)(sp - slots) : strlen(slots);
        memcpy(buf, slots, n);
        buf[n] = 0;
        V sname = intern(buf);
        dslots = cons(make_slotdef(sname, list(1, intern_kw(buf)), NIL), dslots);
        slots = sp ? sp + 1 : NULL;
    }
    return make_class(intern(name), supers, CK_CONDITION, nreverse_list(dslots));
}

static V class_of(V x) {
    switch (type_of(x)) {
    case T_FIXNUM: return C_FIXNUM;
    case T_CHAR: return C_CHARACTER;
    case T_CONS: return C_CONS;
    case T_SYMBOL:
        if (x == NIL) return C_NULL;
        return (SYM(x)->flags & SYM_KEYWORD) ? C_KEYWORD : C_SYMBOL;
    case T_STRING: return C_STRING;
    case T_FLOAT: return C_FLOAT;
    case T_BIGNUM: return C_BIGNUM;
    case T_RATIO: return C_RATIO;
    case T_VECTOR: return (x->flags & (F_ADJUSTABLE | F_FILLPTR)) ? C_VECTOR : C_SIMPLE_VECTOR;
    case T_ARRAY: return C_ARRAY;
    case T_HASH: return C_HASH;
    case T_CLOSURE: case T_BUILTIN: return C_FUNCTION;
    case T_GENERIC: return C_GENERIC;
    case T_STREAM: return x->u.stream->kind == ST_FILE ? C_FILE_STREAM : x->u.stream->kind <= ST_STRING_OUT ? C_STRING_STREAM : C_STREAM;
    case T_CLASS:
        return x->u.cls->kind == CK_BUILTIN ? C_BUILTIN_CLASS : x->u.cls->kind == CK_STRUCT ? C_STRUCTURE_CLASS : C_STANDARD_CLASS;
    case T_INSTANCE: return x->u.inst.cls;
    }
    return C_T;
}

static bool subclassp(V c1, V c2) {
    if (c1 == c2 || c2 == C_T) return true;
    return memq(c2, c1->u.cls->cpl);
}

static bool is_condition(V x) {
    return IS_PTR(x) && x->type == T_INSTANCE && x->u.inst.cls->u.cls->kind == CK_CONDITION;
}

// ---------- instances ----------
static V allocate_instance(V cls) {
    V obj = alloc(T_INSTANCE);
    obj->u.inst.cls = cls;
    obj->u.inst.slots = NIL;
    int64_t n = length(cls->u.cls->slots);
    obj->u.inst.slots = make_vector(n, UNBOUND);
    return obj;
}

static int slot_index(V obj, V name, V *sd_out) {
    int i = 0;
    for (V s = obj->u.inst.cls->u.cls->slots; s != NIL; s = CDR(s), i++)
        if (CAR(s)->u.vec.items[SD_NAME] == name) {
            if (sd_out) *sd_out = CAR(s);
            return i;
        }
    return -1;
}

static V *slot_place(V obj, V name) {
    if (!IS_PTR(obj) || obj->type != T_INSTANCE) type_error(obj, "STANDARD-OBJECT");
    V sd;
    int i = slot_index(obj, name, &sd);
    if (i < 0) lerror("the slot ~S is missing from the object ~S", name, obj);
    if (sd->u.vec.items[SD_ALLOC] == intern_kw("CLASS")) {
        V cell = sd->u.vec.items[SD_SHARED];
        return &CAR(cell);
    }
    return &obj->u.inst.slots->u.vec.items[i];
}

static V slot_value(V obj, V name) {
    V v = *slot_place(obj, name);
    if (v == UNBOUND)
        signal_error(make_condition("UNBOUND-SLOT", list(4, intern_kw("NAME"), name, intern_kw("INSTANCE"), obj)));
    return v;
}

// Fills slots from initargs, then from initforms (shared-initialize with t).
static void init_slots(V obj, int n, V *initargs) {
    Class *c = obj->u.inst.cls->u.cls;
    int i = 0;
    for (V s = c->slots; s != NIL; s = CDR(s), i++) {
        V *sd = CAR(s)->u.vec.items;
        V *place = sd[SD_ALLOC] == intern_kw("CLASS") ? &CAR(sd[SD_SHARED]) : &obj->u.inst.slots->u.vec.items[i];
        bool set = false;
        for (V ia = sd[SD_INITARGS]; ia != NIL && !set; ia = CDR(ia))
            for (int k = 0; k + 1 < n; k += 2)
                if (initargs[k] == CAR(ia)) { *place = initargs[k + 1]; set = true; break; }
        if (!set && *place == UNBOUND && sd[SD_INITFN] != NIL) {
            V f = sd[SD_INITFN];
            *place = apply(f, 0, NULL);
        }
    }
}

// The initargs with the class's default initargs added.
static V with_default_initargs(V cls, V initargs) {
    for (V l = cls->u.cls->cpl; l != NIL; l = CDR(l))
        for (V d = CAR(l)->u.cls->initargs; d != NIL; d = CDDR(d)) {
            V key = CAR(d);
            bool present = false;
            for (V p = initargs; p != NIL; p = CDDR(p))
                if (CAR(p) == key) present = true;
            if (!present) initargs = cons(key, cons(apply(CADR(d), 0, NULL), list_from(0, NULL, initargs)));
        }
    return initargs;
}

static V make_condition(const char *clsname, V initargs) {
    V cls = find_class(intern(clsname), true);
    V obj = allocate_instance(cls);
    initargs = with_default_initargs(cls, initargs);
    int n = (int)length(initargs);
    V argv[n ? n : 1];
    for (int i = 0; i < n; i++) { argv[i] = CAR(initargs); initargs = CDR(initargs); }
    init_slots(obj, n, argv);
    return obj;
}

// ---------- generic functions ----------
static V make_generic(V name, V ll) {
    V g = alloc(T_GENERIC);
    Generic *gf = xmalloc(sizeof *gf);
    gf->name = name;
    gf->methods = NIL;
    gf->lambda_list = ll;
    gf->nreq = 0;
    for (V l = ll; CONSP(l) && !(SYMBOLP(CAR(l)) && sym_name(CAR(l))[0] == '&'); l = CDR(l)) gf->nreq++;
    g->u.gf = gf;
    return g;
}

static V ensure_generic(V name, V ll) {
    V *place;
    if (CONSP(name)) place = &SYM(CADR(name))->setf;
    else place = &SYM(name)->fn;
    if (*place != UNBOUND && *place != NIL && IS_PTR(*place) && (*place)->type == T_GENERIC) {
        if (ll != NIL && (*place)->u.gf->methods == NIL) {
            V g = *place;
            g->u.gf->lambda_list = ll;
            g->u.gf->nreq = 0;
            for (V l = ll; CONSP(l) && !(SYMBOLP(CAR(l)) && sym_name(CAR(l))[0] == '&'); l = CDR(l)) g->u.gf->nreq++;
        }
        return *place;
    }
    V g = make_generic(name, ll);
    *place = g;
    return g;
}

static bool spec_applies(V spec, V arg) {
    if (CONSP(spec)) return eql(CADR(spec), arg); // (eql value)
    return subclassp(class_of(arg), spec);
}

// <0 if spec a is more specific than b for arg
static int spec_cmp(V a, V b, V arg) {
    if (a == b) return 0;
    if (CONSP(a)) return CONSP(b) ? 0 : -1;
    if (CONSP(b)) return 1;
    for (V l = class_of(arg)->u.cls->cpl; l != NIL; l = CDR(l)) {
        if (CAR(l) == a) return -1;
        if (CAR(l) == b) return 1;
    }
    return 0;
}

static int method_cmp(V m1, V m2, int n, V *argv) {
    V s1 = m1->u.vec.items[M_SPECS], s2 = m2->u.vec.items[M_SPECS];
    for (int i = 0; s1 != NIL && s2 != NIL && i < n; i++, s1 = CDR(s1), s2 = CDR(s2)) {
        int c = spec_cmp(CAR(s1), CAR(s2), argv[i]);
        if (c) return c;
    }
    return 0;
}

static V KW_AROUND, KW_BEFORE, KW_AFTER;

static V invoke_chain(V chain, int n, V *argv);

static V call_method(V m, V next, int n, V *argv) {
    size_t sd = sdepth;
    bind_special(DYN_NEXT, next);
    V r = apply(m->u.vec.items[M_FN], n, argv);
    unbind_to(sd);
    return r;
}

static V make_chain(V arounds, V befores, V primaries, V afters, V args) {
    V c = make_vector(5, NIL);
    V *it = c->u.vec.items;
    it[0] = arounds; it[1] = befores; it[2] = primaries; it[3] = afters; it[4] = args;
    return c;
}

static _Noreturn void no_method(V gf, int n, V *argv, const char *what) {
    lerror(what, gf->u.gf->name, list_from(n, argv, NIL));
}

static V invoke_chain(V chain, int n, V *argv) {
    V *it = chain->u.vec.items;
    V args = list_from(n, argv, NIL);
    if (it[0] != NIL) {
        V next = make_chain(CDR(it[0]), it[1], it[2], it[3], args);
        return call_method(CAR(it[0]), next, n, argv);
    }
    V empty = make_chain(NIL, NIL, NIL, NIL, args);
    for (V b = it[1]; b != NIL; b = CDR(b)) call_method(CAR(b), empty, n, argv);
    if (it[2] == NIL) {
        V gf = it[4]; // never: checked by call_gf
        (void)gf;
        lerror("no next method");
    }
    V next = make_chain(NIL, NIL, CDR(it[2]), NIL, args);
    V r = call_method(CAR(it[2]), next, n, argv);
    if (it[3] != NIL) {
        int mn = mv_n;
        V saved[MV_MAX];
        if (mn == 1) saved[0] = r;
        else memcpy(saved, mv, sizeof saved);
        for (V a = it[3]; a != NIL; a = CDR(a)) call_method(CAR(a), empty, n, argv);
        if (mn == 1) { mv_n = 1; return saved[0]; }
        memcpy(mv, saved, sizeof saved);
        mv_n = mn;
        return mn ? mv[0] : NIL;
    }
    return r;
}

static V sort_methods(V ms, int n, V *argv, bool reverse) {
    // insertion sort, most specific first
    V sorted = NIL;
    for (; ms != NIL; ms = CDR(ms)) {
        V m = CAR(ms);
        V *p = &sorted;
        while (*p != NIL && method_cmp(CAR(*p), m, n, argv) <= 0) p = &CDR(*p);
        *p = cons(m, *p);
    }
    return reverse ? nreverse_list(sorted) : sorted;
}

static V call_gf(V g, int n, V *argv) {
    Generic *gf = g->u.gf;
    if (n < gf->nreq) program_error("too few arguments to the generic function ~S", gf->name);
    V arounds = NIL, befores = NIL, primaries = NIL, afters = NIL;
    for (V l = gf->methods; l != NIL; l = CDR(l)) {
        V m = CAR(l);
        bool ok = true;
        int i = 0;
        for (V s = m->u.vec.items[M_SPECS]; s != NIL; s = CDR(s), i++)
            if (!spec_applies(CAR(s), argv[i])) { ok = false; break; }
        if (!ok) continue;
        V q = m->u.vec.items[M_QUAL];
        if (q == NIL) primaries = cons(m, primaries);
        else if (CAR(q) == KW_AROUND) arounds = cons(m, arounds);
        else if (CAR(q) == KW_BEFORE) befores = cons(m, befores);
        else if (CAR(q) == KW_AFTER) afters = cons(m, afters);
        else primaries = cons(m, primaries);
    }
    if (primaries == NIL) {
        if (gf->name == intern("PRINT-OBJECT")) lerror("no print-object method");
        lerror("there is no applicable method for the generic function ~S when called with the arguments ~S", gf->name, list_from(n, argv, NIL));
    }
    arounds = sort_methods(arounds, n, argv, false);
    befores = sort_methods(befores, n, argv, false);
    primaries = sort_methods(primaries, n, argv, false);
    afters = sort_methods(afters, n, argv, true);
    return invoke_chain(make_chain(arounds, befores, primaries, afters, NIL), n, argv);
}

static void add_method(V g, V quals, V specs, V fn) {
    Generic *gf = g->u.gf;
    V m = make_vector(M_SIZE, NIL);
    m->u.vec.items[M_QUAL] = quals;
    m->u.vec.items[M_SPECS] = specs;
    m->u.vec.items[M_FN] = fn;
    m->u.vec.items[M_GF] = g;
    // replace a method with the same qualifiers and specializers
    for (V l = gf->methods; l != NIL; l = CDR(l)) {
        V *o = CAR(l)->u.vec.items;
        if (equal(o[M_QUAL], quals) && equal(o[M_SPECS], specs)) {
            CAR(l) = m;
            return;
        }
    }
    gf->methods = cons(m, gf->methods);
}

// ---------- condition reports and printing ----------
static void report_condition(V c, V s) {
    for (V l = c->u.inst.cls->u.cls->cpl; l != NIL; l = CDR(l)) {
        V r = CAR(l)->u.cls->report;
        if (r == NIL) continue;
        if (STRINGP(r)) s_puts(s, r->u.str.s, r->u.str.len);
        else funcall2(r, c, s);
        return;
    }
    V name = c->u.inst.cls->u.cls->name;
    V fc = NIL, fa = NIL;
    int i;
    if ((i = slot_index(c, intern("FORMAT-CONTROL"), NULL)) >= 0) {
        fc = c->u.inst.slots->u.vec.items[i];
        int j = slot_index(c, intern("FORMAT-ARGUMENTS"), NULL);
        fa = j >= 0 ? c->u.inst.slots->u.vec.items[j] : NIL;
        if (fa == UNBOUND) fa = NIL;
    }
    if (fc != NIL && fc != UNBOUND) {
        int n = (int)length(fa);
        V argv[n ? n : 1];
        for (int k = 0; k < n; k++) { argv[k] = CAR(fa); fa = CDR(fa); }
        lformat(s, fc, n, argv);
        return;
    }
    V cls = c->u.inst.cls;
    if (subclassp(cls, find_class(intern("TYPE-ERROR"), true))) {
        V a[2] = {slot_value(c, intern("DATUM")), slot_value(c, intern("EXPECTED-TYPE"))};
        lformat(s, mkstr("The value~%  ~S~%is not of type~%  ~S"), 2, a);
    } else if (subclassp(cls, find_class(intern("UNBOUND-VARIABLE"), true))) {
        V a[1] = {slot_value(c, intern("NAME"))};
        lformat(s, mkstr("The variable ~S is unbound."), 1, a);
    } else if (subclassp(cls, find_class(intern("UNDEFINED-FUNCTION"), true))) {
        V a[1] = {slot_value(c, intern("NAME"))};
        lformat(s, mkstr("The function ~S is undefined."), 1, a);
    } else if (subclassp(cls, find_class(intern("UNBOUND-SLOT"), true))) {
        V a[2] = {slot_value(c, intern("NAME")), slot_value(c, intern("INSTANCE"))};
        lformat(s, mkstr("The slot ~S is unbound in the object ~S."), 2, a);
    } else if (subclassp(cls, find_class(intern("ARITHMETIC-ERROR"), true))) {
        V a[2] = {name, slot_value(c, intern("OPERANDS"))};
        lformat(s, mkstr("arithmetic error ~S signalled~@[~%Operation was (/ ~{~S~^ ~})~]"), 2, a);
    } else if (subclassp(cls, find_class(intern("END-OF-FILE"), true))) {
        s_putstr(s, "end of file");
    } else {
        V a[1] = {name};
        lformat(s, mkstr("Condition ~S was signalled."), 1, a);
    }
}

static V default_print_object(int n, V *a) {
    V x = a[0], s = a[1];
    bool esc = sym_value(V_PRINT_ESCAPE) != NIL;
    Class *c = x->u.inst.cls->u.cls;
    if (c->kind == CK_CONDITION && !esc) {
        report_condition(x, s);
        return x;
    }
    if (c->kind == CK_STRUCT) {
        s_puts(s, "#S(", 3);
        prin_obj(c->name, s, true, 0);
        int i = 0;
        for (V l = c->slots; l != NIL; l = CDR(l), i++) {
            s_puts(s, " :", 2);
            s_putstr(s, sym_name(CAR(l)->u.vec.items[SD_NAME]));
            s_putc(s, ' ');
            prin_obj(x->u.inst.slots->u.vec.items[i], s, esc, 1);
        }
        s_putc(s, ')');
        return x;
    }
    s_puts(s, "#<", 2);
    prin_obj(c->name, s, true, 0);
    if (c->kind == CK_CONDITION) {
        s_putc(s, ' ');
        V str = make_stream(ST_STRING_OUT, 2);
        str->u.stream->str = make_buffer();
        report_condition(x, str);
        prin_obj(str->u.stream->str, s, true, 0);
    } else {
        char buf[32];
        snprintf(buf, sizeof buf, " {%lX}", (unsigned long)((uintptr_t)x >> 5 & 0xFFFFFF));
        s_putstr(s, buf);
    }
    s_putc(s, '>');
    return x;
}

static void print_object_dispatch(V x, V s) {
    V argv[2] = {x, s};
    if (!GF_PRINT_OBJECT || GF_PRINT_OBJECT->u.gf->methods == NIL || CDR(GF_PRINT_OBJECT->u.gf->methods) == NIL) {
        default_print_object(2, argv);
        return;
    }
    call_gf(GF_PRINT_OBJECT, 2, argv);
}

// ---------- types ----------
static bool sym_is(V s, const char *name) { return SYMBOLP(s) && !strcmp(sym_name(s), name); }

static bool in_range(V x, V lo, V hi) {
    if (lo != NIL && !sym_is(lo, "*")) {
        if (CONSP(lo)) { if (num_cmp(x, CAR(lo)) <= 0) return false; }
        else if (num_cmp(x, lo) < 0) return false;
    }
    if (hi != NIL && !sym_is(hi, "*")) {
        if (CONSP(hi)) { if (num_cmp(x, CAR(hi)) >= 0) return false; }
        else if (num_cmp(x, hi) > 0) return false;
    }
    return true;
}

static bool typep(V x, V type) {
    if (IS_PTR(type) && type->type == T_CLASS) return subclassp(class_of(x), type);
    if (SYMBOLP(type)) {
        if (type == T) return true;
        if (type == NIL) return false;
        Symbol *s = SYM(type);
        if (s->type != NIL) return typep(x, apply(s->type, 0, NULL));
        if (s->cls != NIL) return subclassp(class_of(x), s->cls);
        const char *n = sym_name(type);
        if (!strcmp(n, "ATOM")) return !CONSP(x);
        if (!strcmp(n, "BOOLEAN")) return x == T || x == NIL;
        if (!strcmp(n, "BIT")) return x == MKFIX(0) || x == MKFIX(1);
        if (!strcmp(n, "SINGLE-FLOAT") || !strcmp(n, "DOUBLE-FLOAT") || !strcmp(n, "SHORT-FLOAT") || !strcmp(n, "LONG-FLOAT")) return floatp(x);
        if (!strcmp(n, "STANDARD-CHAR") || !strcmp(n, "BASE-CHAR")) return IS_CHR(x);
        if (!strcmp(n, "SIMPLE-STRING") || !strcmp(n, "BASE-STRING") || !strcmp(n, "SIMPLE-BASE-STRING")) return STRINGP(x);
        if (!strcmp(n, "COMPILED-FUNCTION")) return IS_PTR(x) && (x->type == T_CLOSURE || x->type == T_BUILTIN);
        if (!strcmp(n, "SIMPLE-ARRAY")) return VECTORP(x) || STRINGP(x) || (IS_PTR(x) && x->type == T_ARRAY);
        if (!strcmp(n, "SIMPLE-BIT-VECTOR") || !strcmp(n, "BIT-VECTOR")) return VECTORP(x);
        if (!strcmp(n, "EXTENDED-CHAR")) return false;
        if (!strcmp(n, "SIGNED-BYTE") || !strcmp(n, "UNSIGNED-BYTE")) return integerp(x) && (n[0] == 'S' || int_sign(x) >= 0);
        if (!strcmp(n, "PATHNAME")) return STRINGP(x);
        if (!strcmp(n, "PACKAGE")) return false;
        if (!strcmp(n, "RANDOM-STATE")) return false;
        if (!strcmp(n, "COMPLEX")) return false;
        if (!strcmp(n, "METHOD") || !strcmp(n, "STANDARD-METHOD")) return VECTORP(x) && x->u.vec.len == M_SIZE;
        lerror("unknown type specifier ~S", type);
    }
    if (CONSP(type)) {
        V head = CAR(type), args = CDR(type);
        if (SYMBOLP(head) && SYM(head)->type != NIL) return typep(x, apply(SYM(head)->type, (int)length(args), NULL) == NIL ? NIL : funcall1(SYM(head)->type, args));
        const char *n = SYMBOLP(head) ? sym_name(head) : "";
        if (!strcmp(n, "OR")) { for (; args != NIL; args = CDR(args)) if (typep(x, CAR(args))) return true; return false; }
        if (!strcmp(n, "AND")) { for (; args != NIL; args = CDR(args)) if (!typep(x, CAR(args))) return false; return true; }
        if (!strcmp(n, "NOT")) return !typep(x, CAR(args));
        if (!strcmp(n, "MEMBER")) { for (; args != NIL; args = CDR(args)) if (eql(x, CAR(args))) return true; return false; }
        if (!strcmp(n, "EQL")) return eql(x, CAR(args));
        if (!strcmp(n, "SATISFIES")) return funcall1(CAR(args), x) != NIL;
        if (!strcmp(n, "INTEGER")) return integerp(x) && in_range(x, car(args), CADR(args));
        if (!strcmp(n, "RATIONAL")) return rationalp(x) && in_range(x, car(args), CADR(args));
        if (!strcmp(n, "REAL") || !strcmp(n, "NUMBER")) return numberp(x) && in_range(x, car(args), CADR(args));
        if (!strcmp(n, "FLOAT") || !strcmp(n, "SINGLE-FLOAT") || !strcmp(n, "DOUBLE-FLOAT")) return floatp(x) && in_range(x, car(args), CADR(args));
        if (!strcmp(n, "MOD")) return integerp(x) && int_sign(x) >= 0 && num_cmp(x, CAR(args)) < 0;
        if (!strcmp(n, "UNSIGNED-BYTE")) {
            if (!integerp(x) || int_sign(x) < 0) return false;
            if (args == NIL || sym_is(CAR(args), "*")) return true;
            return num_cmp(x, int_ash(MKFIX(1), FIX(CAR(args)))) < 0;
        }
        if (!strcmp(n, "SIGNED-BYTE")) {
            if (!integerp(x)) return false;
            if (args == NIL || sym_is(CAR(args), "*")) return true;
            V lim = int_ash(MKFIX(1), FIX(CAR(args)) - 1);
            return num_cmp(x, lim) < 0 && num_cmp(x, num_neg(lim)) >= 0;
        }
        if (!strcmp(n, "CONS")) {
            if (!CONSP(x)) return false;
            if (args != NIL && !sym_is(CAR(args), "*") && !typep(CAR(x), CAR(args))) return false;
            if (CONSP(args) && CDR(args) != NIL && !sym_is(CADR(args), "*") && !typep(CDR(x), CADR(args))) return false;
            return true;
        }
        if (!strcmp(n, "VECTOR") || !strcmp(n, "SIMPLE-VECTOR")) return VECTORP(x) || (!strcmp(n, "VECTOR") && STRINGP(x));
        if (!strcmp(n, "STRING") || !strcmp(n, "SIMPLE-STRING") || !strcmp(n, "BASE-STRING")) {
            if (!STRINGP(x)) return false;
            return args == NIL || sym_is(CAR(args), "*") || (int64_t)x->u.str.len == FIX(CAR(args));
        }
        if (!strcmp(n, "ARRAY") || !strcmp(n, "SIMPLE-ARRAY")) return VECTORP(x) || STRINGP(x) || (IS_PTR(x) && x->type == T_ARRAY);
        if (!strcmp(n, "FUNCTION")) return typep(x, intern("FUNCTION"));
        if (!strcmp(n, "VALUES")) return args == NIL || typep(x, CAR(args));
        if (!strcmp(n, "COMPLEX")) return false;
        return typep(x, head);
    }
    lerror("bad type specifier ~S", type);
}

static V type_of_obj(V x) {
    switch (type_of(x)) {
    case T_FIXNUM: return intern("FIXNUM");
    case T_BIGNUM: return intern("BIGNUM");
    case T_FLOAT: return intern("DOUBLE-FLOAT");
    case T_RATIO: return intern("RATIO");
    case T_CHAR: return intern("CHARACTER");
    case T_SYMBOL:
        if (x == NIL) return intern("NULL");
        if (x == T) return intern("BOOLEAN");
        return (SYM(x)->flags & SYM_KEYWORD) ? intern("KEYWORD") : intern("SYMBOL");
    case T_STRING: return list(2, intern("SIMPLE-STRING"), MKFIX(x->u.str.len));
    case T_VECTOR: return list(2, intern("SIMPLE-VECTOR"), MKFIX(x->u.vec.len));
    case T_CONS: return intern("CONS");
    case T_ARRAY: return list(2, intern("SIMPLE-ARRAY"), x->u.arr.dims);
    case T_CLOSURE: case T_BUILTIN: return intern("FUNCTION");
    default: return class_of(x)->u.cls->name;
    }
}

// ---------- the debugger (top-level error handler) ----------
static Frame *toplevel_frame;
static bool script_mode;

static void invoke_debugger(V cond) {
    V err = sym_value(V_ERROR_OUTPUT);
    s_fresh_line(err);
    V cls = cond->u.inst.cls;
    bool warning = subclassp(cls, find_class(intern("WARNING"), true));
    s_putstr(err, warning ? "WARNING: " : "error: ");
    V msg = print_to_string(cond, false);
    s_puts(err, msg->u.str.s, msg->u.str.len);
    s_putc(err, '\n');
    fflush(stdout);
    fflush(stderr);
    if (script_mode || !toplevel_frame) exit(1);
    unwind_to(toplevel_frame);
}
