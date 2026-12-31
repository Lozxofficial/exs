// The virtual machine: runs bytecode, calls functions, drives generators,
// async functions and the event loop.

enum { SUSP_NONE, SUSP_YIELD, SUSP_AWAIT };

static Value call_native(Obj *f, Value thisv, int argc, Value *argv) {
    if (R.native_depth > 2000) return throw_error(E_RANGE, "Maximum call stack size exceeded");
    R.native_depth++;
    Value r = f->u.nat.fn(thisv, argc, argv, f);
    R.native_depth--;
    return r;
}

static Str *func_name_of(Obj *o) {
    if (!o) return A_empty;
    Prop *p = obj_find(o, K(A_name));
    if (p && p->v.tag == T_STR) return p->v.s;
    if (o->cls == CLS_FUNCTION) return o->u.fn.func->name;
    return A_empty;
}

static uint32_t pc_line(Func *f, uint32_t pc) {
    uint32_t line = 0;
    for (uint32_t i = 0; i + 1 < f->nlines; i += 2) {
        if (f->lines[i] > pc) break;
        line = f->lines[i + 1];
    }
    return line;
}

static Str *stack_trace(void) {
    SB b;
    sb_init(&b);
    int shown = 0;
    for (int i = (int)R.nframes - 1; i >= 0 && shown < 10; i--, shown++) {
        Frame *f = &R.frames[i];
        uint32_t pc = f->pc ? (uint32_t)(f->pc - f->func->code) : 0;
        if (pc) pc--;
        uint32_t line = pc_line(f->func, pc);
        sb_cstr(&b, "\n    at ");
        Str *name = f->callee ? func_name_of(f->callee) : A_empty;
        char buf[64];
        if (name->len) {
            sb_str(&b, name);
            sb_cstr(&b, " (");
        }
        sb_str(&b, f->func->file ? f->func->file : A_empty);
        snprintf(buf, sizeof(buf), ":%u", line);
        sb_cstr(&b, buf);
        if (name->len) sb_cstr(&b, ")");
    }
    return sb_done(&b);
}

// --- frames ---

static bool stack_ok(Value *sp, uint32_t need) {
    return R.nframes < MAX_FRAMES - 1 && sp + need + 64 < R.stack_end;
}

// Sets up a frame for f; the callee, this and arguments are already on the
// stack at args-2 .. args+argc.
static Frame *push_frame(Obj *callee, Func *f, Value thisv, Value *args, uint32_t argc, Value newtarget) {
    Frame *fr = &R.frames[R.nframes++];
    fr->callee = callee;
    fr->func = f;
    fr->pc = f->code;
    fr->args = args;
    fr->argc = argc;
    fr->base = args + argc;
    fr->env = callee ? callee->u.fn.env : NULL;
    // sloppy-mode functions see the global object for a missing this
    if (IS_NULLISH(thisv) && !(f->flags & (FN_STRICT | FN_ARROW))) thisv = V_OBJ(R.global);
    fr->thisv = thisv;
    fr->newtarget = newtarget;
    fr->gen = NULL;
    fr->entry = 0;
    fr->ctor = 0;
    Value *b = fr->base;
    uint32_t np = f->nparams;
    for (uint32_t i = 0; i < np; i++) b[i] = i < argc ? args[i] : V_UNDEF;
    for (uint32_t i = np; i < f->nslots; i++) b[i] = V_UNDEF;
    Value *top = b + f->nslots;
    if (top > R.hwm) R.hwm = top;
    return fr;
}

static Value run(int mode);

// The object new creates for a base constructor.
static Value ordinary_create(Value newtarget, Obj *fallback) {
    Obj *proto = fallback;
    if (newtarget.tag == T_OBJ) {
        Value p = get(newtarget, K(A_prototype));
        TRY(p);
        if (p.tag == T_OBJ) proto = p.o;
    }
    return V_OBJ(obj_new(proto, CLS_OBJECT));
}

static Value gen_create(Obj *callee, Func *f, Value thisv, Value *args, uint32_t argc);
static Value async_start(Obj *callee, Func *f, Value thisv, Value *args, uint32_t argc);

// Calls a function value. The arguments are copied to the VM stack, so the
// caller's array need not stay alive.
static Value call(Value fn, Value thisv, int argc, Value *argv) {
    if (fn.tag != T_OBJ) goto notfn;
    Obj *o = fn.o;
    switch (o->cls) {
    case CLS_NATIVE: {
        Value *sp = R.sp;
        if (!stack_ok(sp, argc + 2)) return throw_error(E_RANGE, "Maximum call stack size exceeded");
        sp[0] = fn;
        sp[1] = thisv;
        for (int i = 0; i < argc; i++) sp[2 + i] = argv[i];
        R.sp = sp + 2 + argc;
        if (R.sp > R.hwm) R.hwm = R.sp;
        Value r = call_native(o, thisv, argc, sp + 2);
        R.sp = sp;
        return r;
    }
    case CLS_BOUND: {
        int n = o->u.bound.argc + argc;
        Value *a = xmalloc((n + 1) * sizeof(Value));
        memcpy(a, o->u.bound.args, o->u.bound.argc * sizeof(Value));
        memcpy(a + o->u.bound.argc, argv, argc * sizeof(Value));
        Value r = call(o->u.bound.target, o->u.bound.thisv, n, a);
        free(a);
        return r;
    }
    case CLS_FUNCTION: {
        Func *f = o->u.fn.func;
        if (f->flags & FN_CLASS) {
            char *n = str_utf8(f->name, NULL);
            Value e = throw_error(E_TYPE, "Class constructor %s cannot be invoked without 'new'", n);
            free(n);
            return e;
        }
        Value *sp = R.sp;
        if (!stack_ok(sp, argc + 2 + f->nslots + f->nparams)) return throw_error(E_RANGE, "Maximum call stack size exceeded");
        sp[0] = fn;
        sp[1] = thisv;
        for (int i = 0; i < argc; i++) sp[2 + i] = argv[i];
        R.sp = sp + 2 + argc;
        Value r;
        if (f->flags & FN_GENERATOR) r = gen_create(o, f, thisv, sp + 2, argc);
        else if (f->flags & FN_ASYNC) r = async_start(o, f, thisv, sp + 2, argc);
        else {
            if (R.native_depth > 2000) {
                R.sp = sp;
                return throw_error(E_RANGE, "Maximum call stack size exceeded");
            }
            Frame *fr = push_frame(o, f, thisv, sp + 2, argc, V_UNDEF);
            fr->entry = 1;
            R.sp = fr->base + f->nslots;
            R.native_depth++;
            r = run(0);
            R.native_depth--;
        }
        R.sp = sp;
        return r;
    }
    }
notfn:;
    Str *d = to_display(fn);
    char *s = str_utf8(d, NULL);
    Value e = throw_error(E_TYPE, "%s is not a function", s);
    free(s);
    return e;
}

static Value construct(Value fn, int argc, Value *argv, Value newtarget) {
    if (!is_constructor(fn)) {
        char *s = str_utf8(to_display(fn), NULL);
        Value e = throw_error(E_TYPE, "%s is not a constructor", s);
        free(s);
        return e;
    }
    Obj *o = fn.o;
    if (o->cls == CLS_BOUND) {
        int n = o->u.bound.argc + argc;
        Value *a = xmalloc((n + 1) * sizeof(Value));
        memcpy(a, o->u.bound.args, o->u.bound.argc * sizeof(Value));
        memcpy(a + o->u.bound.argc, argv, argc * sizeof(Value));
        Value nt = same_value(newtarget, fn) ? o->u.bound.target : newtarget;
        Value r = construct(o->u.bound.target, n, a, nt);
        free(a);
        return r;
    }
    if (o->cls == CLS_NATIVE) {
        Value save = R.newtarget;
        R.newtarget = newtarget;
        Value *sp = R.sp;
        if (!stack_ok(sp, argc + 2)) return throw_error(E_RANGE, "Maximum call stack size exceeded");
        sp[0] = fn;
        sp[1] = V_UNDEF;
        for (int i = 0; i < argc; i++) sp[2 + i] = argv[i];
        R.sp = sp + 2 + argc;
        if (R.sp > R.hwm) R.hwm = R.sp;
        Value r = call_native(o, V_EMPTY, argc, sp + 2);
        R.sp = sp;
        R.newtarget = save;
        return r;
    }
    Func *f = o->u.fn.func;
    Value thisv = V_EMPTY;
    if (!(f->flags & FN_DERIVED)) {
        thisv = ordinary_create(newtarget, R.ObjectProto);
        TRY(thisv);
    }
    Value *sp = R.sp;
    if (!stack_ok(sp, argc + 2 + f->nslots + f->nparams)) return throw_error(E_RANGE, "Maximum call stack size exceeded");
    sp[0] = fn;
    sp[1] = thisv;
    for (int i = 0; i < argc; i++) sp[2 + i] = argv[i];
    R.sp = sp + 2 + argc;
    Frame *fr = push_frame(o, f, thisv, sp + 2, argc, newtarget);
    fr->entry = 1;
    fr->ctor = 1;
    R.sp = fr->base + f->nslots;
    R.native_depth++;
    Value r = run(0);
    R.native_depth--;
    R.sp = sp;
    return r;
}

static Value call_method(Value obj, Key name, int argc, Value *argv) {
    Value f = get(obj, name);
    TRY(f);
    return call(f, obj, argc, argv);
}

// --- closures ---

static Obj *make_function(Func *f, Env *env, Obj *home) {
    Obj *o = obj_new(R.FunctionProto, CLS_FUNCTION);
    o->u.fn.func = f;
    o->u.fn.env = env;
    o->u.fn.home = home;
    o->u.fn.fields = V_UNDEF;
    o->u.fn.thisv = V_UNDEF;
    o->u.fn.newtarget = V_UNDEF;
    return o;
}

static Prop *fn_materialize(Obj *o, Key k) {
    if (o->cls == CLS_BOUND) {
        if (k == K(A_name)) {
            Value t = o->u.bound.target;
            SB b;
            sb_init(&b);
            sb_cstr(&b, "bound ");
            if (t.tag == T_OBJ) sb_str(&b, func_name_of(t.o));
            Prop *p = obj_add(o, k, PF_CONF);
            p->v = V_STR(sb_done(&b));
            return p;
        }
        if (k == K(A_length)) {
            Prop *p = obj_add(o, k, PF_CONF);
            Value l = get(o->u.bound.target, K(A_length));
            double n = l.tag == T_NUM ? l.n - o->u.bound.argc : 0;
            p->v = V_NUM(n < 0 ? 0 : n);
            return p;
        }
        return NULL;
    }
    Func *f = o->u.fn.func;
    if (k == K(A_name)) {
        Prop *p = obj_add(o, k, PF_CONF);
        p->v = V_STR(f->name);
        return p;
    }
    if (k == K(A_length)) {
        Prop *p = obj_add(o, k, PF_CONF);
        p->v = V_NUM(f->length);
        return p;
    }
    if (k == K(A_prototype)) {
        int fl = f->flags;
        if (fl & FN_GENERATOR) {
            Prop *p = obj_add(o, k, PF_WRITE);
            p->v = V_OBJ(obj_new(fl & FN_ASYNC ? R.AsyncGeneratorProto : R.GeneratorProto, CLS_OBJECT));
            return p;
        }
        if (fl & (FN_ARROW | FN_METHOD | FN_ASYNC) && !(fl & FN_CLASS)) return NULL;
        Obj *proto = obj_plain();
        obj_add(proto, K(A_constructor), PF_HIDDEN)->v = V_OBJ(o);
        Prop *p = obj_add(o, k, PF_WRITE);
        p->v = V_OBJ(proto);
        return p;
    }
    return NULL;
}

static void set_function_name(Value fn, Value key, const char *prefix) {
    if (fn.tag != T_OBJ || (fn.o->cls != CLS_FUNCTION && fn.o->cls != CLS_NATIVE)) return;
    Prop *existing = obj_find(fn.o, K(A_name));
    if (existing && fn.o->cls == CLS_FUNCTION && !prefix) return;
    if (!existing && fn.o->cls == CLS_FUNCTION && fn.o->u.fn.func->name->len && !prefix) return;
    SB b;
    sb_init(&b);
    if (prefix) {
        sb_cstr(&b, prefix);
        sb_cstr(&b, " ");
    }
    if (key.tag == T_SYM) {
        sb_cstr(&b, "[");
        if (key.y->desc) sb_str(&b, key.y->desc);
        sb_cstr(&b, "]");
    } else if (key.tag == T_STR)
        sb_str(&b, key.s);
    Str *name = sb_done(&b);
    if (existing) existing->v = V_STR(name);
    else obj_add(fn.o, K(A_name), PF_CONF)->v = V_STR(name);
}

// --- iteration ---

static Obj *iter_new(Obj *proto, Value obj, int kind) {
    Obj *it = obj_new(proto, CLS_ITER);
    it->u.it.obj = obj;
    it->u.it.i = 0;
    it->u.it.kind = kind;
    return it;
}

// One step of a built-in iterator. Returns false when done.
static bool native_iter_step(Obj *it, Value *out) {
    Value o = it->u.it.obj;
    if (IS_UNDEF(o)) return false;
    uint32_t i = it->u.it.i;
    switch (it->u.it.kind) {
    case ITER_ARRAY_VALUES: case ITER_ARRAY_KEYS: case ITER_ARRAY_ENTRIES: {
        uint32_t len;
        if (o.tag == T_OBJ && (o.o->cls == CLS_ARRAY || o.o->cls == CLS_ARGUMENTS)) len = o.o->len;
        else {
            Value r = get_length(o, &len);
            if (IS_EXC(r)) {
                *out = V_EXC;
                return true;
            }
        }
        if (i >= len) {
            it->u.it.obj = V_UNDEF;
            return false;
        }
        it->u.it.i++;
        if (it->u.it.kind == ITER_ARRAY_KEYS) {
            *out = V_NUM(i);
            return true;
        }
        Value v = get_index(o, i);
        if (IS_EXC(v)) {
            *out = v;
            return true;
        }
        if (it->u.it.kind == ITER_ARRAY_VALUES) *out = v;
        else {
            Obj *e = array_new(2);
            e->items[0] = V_NUM(i);
            e->items[1] = v;
            e->len = 2;
            *out = V_OBJ(e);
        }
        return true;
    }
    case ITER_STRING: {
        Str *s = o.s;
        if (i >= s->len) {
            it->u.it.obj = V_UNDEF;
            return false;
        }
        uint32_t n = 1;
        if (s->c[i] >= 0xD800 && s->c[i] < 0xDC00 && i + 1 < s->len && s->c[i + 1] >= 0xDC00 && s->c[i + 1] < 0xE000) n = 2;
        *out = V_STR(str_sub(s, i, i + n));
        it->u.it.i += n;
        return true;
    }
    case ITER_MAP_KEYS: case ITER_MAP_VALUES: case ITER_MAP_ENTRIES: case ITER_SET_VALUES: case ITER_SET_ENTRIES: {
        MapData *m = o.o->u.map;
        while (i < m->n && IS_EMPTY(m->ents[i].k)) i++;
        if (i >= m->n) {
            it->u.it.obj = V_UNDEF;
            return false;
        }
        it->u.it.i = i + 1;
        MapEnt *e = &m->ents[i];
        int k = it->u.it.kind;
        if (k == ITER_MAP_KEYS || k == ITER_SET_VALUES) *out = e->k;
        else if (k == ITER_MAP_VALUES) *out = e->v;
        else {
            Obj *a = array_new(2);
            a->items[0] = e->k;
            a->items[1] = k == ITER_SET_ENTRIES ? e->k : e->v;
            a->len = 2;
            *out = V_OBJ(a);
        }
        return true;
    }
    }
    return false;
}

// [iterator, next] for obj; next is EMPTY for built-in iterators that the
// VM steps directly.
static Value get_iterator_pair(Value obj, Value *next_out, bool async) {
    if (async) {
        Value m = get(obj, &R.sym_asyncIterator->h);
        TRY(m);
        if (!IS_NULLISH(m)) {
            Value it = call(m, obj, 0, NULL);
            TRY(it);
            if (it.tag != T_OBJ) return throw_error(E_TYPE, "Result of the Symbol.asyncIterator method is not an object");
            Value nx = get(it, K(A_next));
            TRY(nx);
            *next_out = nx;
            return it;
        }
    }
    if (obj.tag == T_OBJ && obj.o->cls == CLS_ARRAY) {
        Value m = get(obj, &R.sym_iterator->h);
        TRY(m);
        if (m.tag == T_OBJ && m.o == R.array_values && !async) {
            *next_out = V_EMPTY;
            return V_OBJ(iter_new(R.ArrayIterProto, obj, ITER_ARRAY_VALUES));
        }
    }
    if (obj.tag == T_STR && !async) {
        *next_out = V_EMPTY;
        return V_OBJ(iter_new(R.StringIterProto, obj, ITER_STRING));
    }
    Value m = get(obj, &R.sym_iterator->h);
    TRY(m);
    if (!is_callable(m)) {
        char *s = str_utf8(to_display(obj), NULL);
        Value e = throw_error(E_TYPE, "%s is not iterable", obj.tag == T_OBJ ? "object" : s);
        free(s);
        return e;
    }
    Value it = call(m, obj, 0, NULL);
    TRY(it);
    if (it.tag != T_OBJ) return throw_error(E_TYPE, "Result of the Symbol.iterator method is not an object");
    if (it.o->cls == CLS_ITER && !async) {
        Value nx = get(it, K(A_next));
        TRY(nx);
        if (nx.tag == T_OBJ && nx.o->cls == CLS_NATIVE && nx.o->u.nat.magic == 0x7777) {
            *next_out = V_EMPTY;
            return it;
        }
        *next_out = nx;
        return it;
    }
    Value nx = get(it, K(A_next));
    TRY(nx);
    *next_out = nx;
    return it;
}

__attribute__((unused)) static Value get_iterator(Value obj, bool async) {
    Value next;
    Value it = get_iterator_pair(obj, &next, async);
    TRY(it);
    if (IS_EMPTY(next)) {
        next = get(it, K(A_next));
        TRY(next);
    }
    Obj *pair = array_new(2);
    pair->items[0] = it;
    pair->items[1] = next;
    pair->len = 2;
    return V_OBJ(pair);
}

// Steps an iterator: the value, or EXC; *done when finished.
static Value iter_step(Value iter, Value next, bool *done) {
    if (IS_EMPTY(next)) {
        Value v;
        if (!native_iter_step(iter.o, &v)) {
            *done = true;
            return V_UNDEF;
        }
        *done = false;
        return v;
    }
    Value r = call(next, iter, 0, NULL);
    TRY(r);
    if (r.tag != T_OBJ) return throw_error(E_TYPE, "Iterator result %s is not an object", "value");
    Value d = get(r, K(A_done));
    TRY(d);
    if (truthy(d)) {
        *done = true;
        return V_UNDEF;
    }
    *done = false;
    return get(r, K(A_value));
}

static void iter_close(Value iter) {
    if (iter.tag != T_OBJ || iter.o->cls == CLS_ITER) return;
    bool had = R.has_exc;
    Value exc = R.exc;
    Value ret = get(iter, K(A_return));
    if (!IS_EXC(ret) && is_callable(ret)) call(ret, iter, 0, NULL);
    R.has_exc = had;
    R.exc = exc;
}

// Appends everything an iterable yields to the array a.
static Value spread_into(Obj *a, Value src) {
    if (src.tag == T_OBJ && src.o->cls == CLS_ARRAY) {
        Value m = get(src, &R.sym_iterator->h);
        TRY(m);
        if (m.tag == T_OBJ && m.o == R.array_values) {
            Obj *s = src.o;
            array_reserve(a, a->len + s->len);
            for (uint32_t i = 0; i < s->len; i++) a->items[a->len++] = IS_EMPTY(s->items[i]) ? V_UNDEF : s->items[i];
            return V_UNDEF;
        }
    }
    Value next;
    Value it = get_iterator_pair(src, &next, false);
    TRY(it);
    for (;;) {
        bool done;
        Value v = iter_step(it, next, &done);
        TRY(v);
        if (done) break;
        array_push(a, v);
    }
    return V_UNDEF;
}

// --- for-in ---

static Value for_in_start(Value obj) {
    Obj *e = obj_new(NULL, CLS_FORIN);
    e->u.forin.obj = obj;
    if (IS_NULLISH(obj)) return V_OBJ(e);
    Value ov = to_object(obj);
    TRY(ov);
    e->u.forin.obj = ov;
    uint32_t cap = 16, n = 0;
    Value *keys = xmalloc(cap * sizeof(Value));
    Obj *seen = obj_new(NULL, CLS_OBJECT); // a set of names already listed
    for (Obj *o = ov.o; o; o = o->proto) {
        Value *ks;
        uint32_t kn;
        own_keys(o, &ks, &kn, false, true, false);
        for (uint32_t i = 0; i < kn; i++) {
            Key k = to_key(ks[i]);
            if (obj_find(seen, k)) continue;
            obj_add(seen, k, PF_DEFAULT);
            // only enumerable ones are listed (shadowing ones still hide)
            bool en = true;
            Prop *p = obj_find(o, k);
            if (p) en = p->flags & PF_ENUM;
            else if (ks[i].s == A_length) en = false;
            if (!en) continue;
            if (n == cap) {
                cap *= 2;
                keys = xrealloc(keys, cap * sizeof(Value));
            }
            keys[n++] = V_STR((Str *)k);
        }
        free(ks);
    }
    e->u.forin.keys = keys;
    e->u.forin.n = n;
    return V_OBJ(e);
}

// --- generators ---

static void save_frame(Gen *g, Frame *fr, Value *sp, uint8_t *pc) {
    Value *start = fr->args - 2;
    uint32_t n = sp - start;
    if (n > g->nsaved || !g->saved) g->saved = xrealloc(g->saved, (n + 1) * sizeof(Value));
    memcpy(g->saved, start, n * sizeof(Value));
    g->nsaved = n;
    g->nargs = fr->argc;
    g->pc = pc - fr->func->code;
    g->env = fr->env;
    g->thisv = fr->thisv;
    g->newtarget = fr->newtarget;
    // the handlers of this frame
    uint32_t fi = R.nframes - 1, k = R.nhandlers;
    while (k && R.handlers[k - 1].frame == fi) k--;
    g->nhandlers = R.nhandlers - k;
    if (g->nhandlers) {
        g->handlers = xrealloc(g->handlers, g->nhandlers * sizeof(Handler));
        memcpy(g->handlers, R.handlers + k, g->nhandlers * sizeof(Handler));
    }
    R.nhandlers = k;
}

static Value gen_create(Obj *callee, Func *f, Value thisv, Value *args, uint32_t argc) {
    Obj *proto;
    Value pv = get(V_OBJ(callee), K(A_prototype));
    TRY(pv);
    bool async = f->flags & FN_ASYNC;
    proto = pv.tag == T_OBJ ? pv.o : async ? R.AsyncGeneratorProto : R.GeneratorProto;
    Obj *go = obj_new(proto, CLS_GENERATOR);
    Gen *g = xcalloc(1, sizeof(Gen));
    go->u.gen = g;
    g->func = f;
    g->callee = callee;
    g->async = async;
    g->state = GEN_START;
    if (!stack_ok(args + argc, f->nslots + 16)) return throw_error(E_RANGE, "Maximum call stack size exceeded");
    Frame *fr = push_frame(callee, f, thisv, args, argc, V_UNDEF);
    save_frame(g, fr, fr->base + f->nslots, fr->pc);
    R.nframes--;
    return V_OBJ(go);
}

// Runs a suspended generator or async function until it yields, awaits or
// finishes. mode: 0 send v, 1 throw v, 2 return v. *outcome: SUSP_YIELD,
// SUSP_AWAIT, or SUSP_NONE when it finished (the result is the return value).
static Value gen_resume(Obj *go, int mode, Value v, int *outcome) {
    Gen *g = go->u.gen;
    *outcome = SUSP_NONE;
    if (g->state == GEN_RUNNING) return throw_error(E_TYPE, "Generator is already running");
    if (g->state == GEN_START && mode != 0) g->state = GEN_DONE;
    if (g->state == GEN_DONE) {
        if (mode == 1) return throw_value(v);
        return mode == 2 ? v : V_UNDEF;
    }
    Value *sp = R.sp;
    if (!stack_ok(sp, g->nsaved + g->func->nslots + 8)) return throw_error(E_RANGE, "Maximum call stack size exceeded");
    memcpy(sp, g->saved, g->nsaved * sizeof(Value));
    Frame *fr = &R.frames[R.nframes++];
    fr->callee = g->callee;
    fr->func = g->func;
    fr->pc = g->func->code + g->pc;
    fr->args = sp + 2;
    fr->argc = g->nargs;
    fr->base = sp + 2 + g->nargs;
    fr->env = g->env;
    fr->thisv = g->thisv;
    fr->newtarget = g->newtarget;
    fr->gen = go;
    fr->entry = 1;
    fr->ctor = 0;
    Value *top = sp + g->nsaved;
    for (uint32_t i = 0; i < g->nhandlers; i++) {
        if (R.nhandlers == R.caphandlers) {
            R.caphandlers = R.caphandlers ? R.caphandlers * 2 : 64;
            R.handlers = xrealloc(R.handlers, R.caphandlers * sizeof(Handler));
        }
        Handler h = g->handlers[i];
        h.frame = R.nframes - 1;
        R.handlers[R.nhandlers++] = h;
    }
    g->nhandlers = 0;
    bool started = g->state != GEN_START;
    g->state = GEN_RUNNING;
    if (started && mode == 0) *top++ = v;
    R.sp = top;
    if (top > R.hwm) R.hwm = top;
    int run_mode = 0;
    if (mode == 1) {
        R.exc = v;
        R.has_exc = true;
        run_mode = 1;
    } else if (mode == 2) {
        R.retval = v;
        R.exc = V_OBJ(R.retsig);
        R.has_exc = true;
        run_mode = 1;
    }
    R.suspend = SUSP_NONE;
    R.native_depth++;
    Value r = run(run_mode);
    R.native_depth--;
    R.sp = sp;
    if (R.suspend != SUSP_NONE) {
        *outcome = R.suspend;
        R.suspend = SUSP_NONE;
        g->state = GEN_SUSPENDED;
        return r;
    }
    g->state = GEN_DONE;
    free(g->saved);
    g->saved = NULL;
    g->nsaved = 0;
    if (IS_EXC(r) && R.exc.tag == T_OBJ && R.exc.o == R.retsig) {
        R.has_exc = false;
        Value rv = R.retval;
        R.retval = V_UNDEF;
        return rv;
    }
    return r;
}

// --- promises ---

static Obj *promise_new_proto(Obj *proto) {
    Obj *p = obj_new(proto ? proto : R.PromiseProto, CLS_PROMISE);
    p->u.promise = xcalloc(1, sizeof(Promise));
    p->u.promise->result = V_UNDEF;
    return p;
}
static Obj *promise_new(void) { return promise_new_proto(NULL); }

enum { JOB_CALL, JOB_REACTION, JOB_THENABLE };

static void enqueue_job(Value fn, Value arg, Value a2, Value a3, int kind) {
    if (!R.jobcap || (R.jobtail + 1) % R.jobcap == R.jobhead) {
        uint32_t oc = R.jobcap, nc = oc ? oc * 2 : 256;
        Job *nj = xmalloc(nc * sizeof(Job));
        uint32_t n = 0;
        for (uint32_t i = R.jobhead; oc && i != R.jobtail; i = (i + 1) % oc) nj[n++] = R.jobs[i];
        free(R.jobs);
        R.jobs = nj;
        R.jobcap = nc;
        R.jobhead = 0;
        R.jobtail = n;
    }
    R.jobs[R.jobtail] = (Job){fn, arg, a2, a3, kind};
    R.jobtail = (R.jobtail + 1) % R.jobcap;
}

static void promise_settle(Obj *p, int state, Value v) {
    Promise *pr = p->u.promise;
    if (pr->state) return;
    pr->state = state;
    pr->result = v;
    for (uint32_t i = 0; i < pr->nreact; i++) {
        Value *r = &pr->reactions[i * 3];
        enqueue_job(V_NUM(state), v, state == 1 ? r[0] : r[1], r[2], JOB_REACTION);
    }
    free(pr->reactions);
    pr->reactions = NULL;
    pr->nreact = pr->capreact = 0;
    if (state == 2 && !pr->handled) {
        if (R.nrej == R.caprej) {
            R.caprej = R.caprej ? R.caprej * 2 : 16;
            R.rejections = xrealloc(R.rejections, R.caprej * sizeof(Obj *));
        }
        R.rejections[R.nrej++] = p;
    }
}

static void promise_reject(Obj *p, Value v) { promise_settle(p, 2, v); }

static Value resolve_fn(Value thisv, int argc, Value *argv, Obj *self);
static Value reject_fn(Value thisv, int argc, Value *argv, Obj *self);

static void make_resolving(Obj *p, Value *res, Value *rej) {
    Obj *flag = obj_new(NULL, CLS_OBJECT);
    Obj *a = native_new("", resolve_fn, 1, 0);
    a->u.nat.data[0] = V_OBJ(p);
    a->u.nat.data[1] = V_OBJ(flag);
    Obj *b = native_new("", reject_fn, 1, 0);
    b->u.nat.data[0] = V_OBJ(p);
    b->u.nat.data[1] = V_OBJ(flag);
    *res = V_OBJ(a);
    *rej = V_OBJ(b);
}

static void promise_resolve(Obj *p, Value v) {
    if (p->u.promise->state) return;
    if (v.tag == T_OBJ && v.o == p) {
        promise_reject(p, V_OBJ(make_error(E_TYPE, str_c("Chaining cycle detected for promise #<Promise>"))));
        return;
    }
    if (v.tag != T_OBJ) {
        promise_settle(p, 1, v);
        return;
    }
    Value then = get(v, K(A_then));
    if (IS_EXC(then)) {
        R.has_exc = false;
        promise_reject(p, R.exc);
        return;
    }
    if (!is_callable(then)) {
        promise_settle(p, 1, v);
        return;
    }
    enqueue_job(then, v, V_OBJ(p), V_UNDEF, JOB_THENABLE);
}

static Value resolve_fn(Value thisv, int argc, Value *argv, Obj *self) {
    Obj *flag = self->u.nat.data[1].o;
    if (flag->frozen) return V_UNDEF;
    flag->frozen = 1;
    promise_resolve(self->u.nat.data[0].o, argc ? argv[0] : V_UNDEF);
    return V_UNDEF;
}
static Value reject_fn(Value thisv, int argc, Value *argv, Obj *self) {
    Obj *flag = self->u.nat.data[1].o;
    if (flag->frozen) return V_UNDEF;
    flag->frozen = 1;
    promise_reject(self->u.nat.data[0].o, argc ? argv[0] : V_UNDEF);
    return V_UNDEF;
}

// onf/onr: functions, async function/generator objects (resumed directly),
// or undefined. child: the promise then() returned, or undefined.
static void promise_then(Obj *p, Value onf, Value onr, Obj *child) {
    Promise *pr = p->u.promise;
    Value c = child ? V_OBJ(child) : V_UNDEF;
    if (pr->state == 2 && !pr->handled) {
        for (uint32_t i = 0; i < R.nrej; i++)
            if (R.rejections[i] == p) {
                R.rejections[i] = R.rejections[--R.nrej];
                break;
            }
    }
    pr->handled = 1;
    if (pr->state) {
        enqueue_job(V_NUM(pr->state), pr->result, pr->state == 1 ? onf : onr, c, JOB_REACTION);
        return;
    }
    if (pr->nreact == pr->capreact) {
        pr->capreact = pr->capreact ? pr->capreact * 2 : 2;
        pr->reactions = xrealloc(pr->reactions, pr->capreact * 3 * sizeof(Value));
    }
    Value *r = &pr->reactions[pr->nreact++ * 3];
    r[0] = onf;
    r[1] = onr;
    r[2] = c;
}

static Value promise_resolved(Value v) {
    if (v.tag == T_OBJ && v.o->cls == CLS_PROMISE && v.o->proto == R.PromiseProto) return v;
    Obj *p = promise_new();
    promise_resolve(p, v);
    return V_OBJ(p);
}

// --- async functions ---

static void async_step(Obj *a, int mode, Value v);
static void asyncgen_step(Obj *g, int mode, Value v);

static Value async_start(Obj *callee, Func *f, Value thisv, Value *args, uint32_t argc) {
    Obj *a = obj_new(NULL, CLS_ASYNCFN);
    Gen *g = xcalloc(1, sizeof(Gen));
    a->u.gen = g;
    g->func = f;
    g->callee = callee;
    g->state = GEN_START;
    g->async = 1;
    g->promise = promise_new();
    if (!stack_ok(args + argc, f->nslots + 16)) return throw_error(E_RANGE, "Maximum call stack size exceeded");
    Frame *fr = push_frame(callee, f, thisv, args, argc, V_UNDEF);
    save_frame(g, fr, fr->base + f->nslots, fr->pc);
    R.nframes--;
    Obj *promise = g->promise;
    async_step(a, 0, V_UNDEF);
    return V_OBJ(promise);
}

static void await_value(Obj *who, Value v) {
    Value p = promise_resolved(v);
    if (IS_EXC(p)) {
        R.has_exc = false;
        Obj *q = promise_new();
        promise_reject(q, R.exc);
        p = V_OBJ(q);
    }
    promise_then(p.o, V_OBJ(who), V_OBJ(who), NULL);
}

static void async_step(Obj *a, int mode, Value v) {
    int outcome;
    Value r = gen_resume(a, mode, v, &outcome);
    Gen *g = a->u.gen;
    if (IS_EXC(r)) {
        R.has_exc = false;
        promise_reject(g->promise, R.exc);
        return;
    }
    if (outcome == SUSP_AWAIT) {
        await_value(a, r);
        return;
    }
    promise_resolve(g->promise, r);
}

// async generators: requests are queued [kind, value, promise]
static void asyncgen_drain(Obj *go);

static void asyncgen_settle_head(Obj *go, int state, Value v, bool done) {
    Gen *g = go->u.gen;
    if (!g->qlen) return;
    Obj *p = g->queue[2].o;
    memmove(g->queue, g->queue + 3, (g->qlen - 1) * 3 * sizeof(Value));
    g->qlen--;
    if (state == 1) promise_resolve(p, make_iter_result(v, done));
    else promise_reject(p, v);
}

static void asyncgen_step(Obj *go, int mode, Value v) {
    int outcome;
    Value r = gen_resume(go, mode, v, &outcome);
    if (IS_EXC(r)) {
        R.has_exc = false;
        asyncgen_settle_head(go, 2, R.exc, true);
        asyncgen_drain(go);
        return;
    }
    if (outcome == SUSP_AWAIT) {
        await_value(go, r);
        return;
    }
    asyncgen_settle_head(go, 1, r, outcome == SUSP_NONE);
    asyncgen_drain(go);
}

static void asyncgen_drain(Obj *go) {
    Gen *g = go->u.gen;
    while (g->qlen && g->state != GEN_RUNNING) {
        int kind = (int)g->queue[0].n;
        Value v = g->queue[1];
        if (g->state == GEN_DONE || (g->state == GEN_START && kind != 0)) {
            g->state = GEN_DONE;
            if (kind == 1) asyncgen_settle_head(go, 2, v, true);
            else asyncgen_settle_head(go, 1, kind == 2 ? v : V_UNDEF, true);
            continue;
        }
        g->state = g->state; // resume with the request
        asyncgen_step(go, kind, v);
        return;
    }
}

static Value asyncgen_enqueue(Value thisv, int kind, Value v) {
    Obj *p = promise_new();
    if (thisv.tag != T_OBJ || thisv.o->cls != CLS_GENERATOR || !thisv.o->u.gen->async) {
        promise_reject(p, V_OBJ(make_error(E_TYPE, str_c("not an async generator"))));
        return V_OBJ(p);
    }
    Obj *go = thisv.o;
    Gen *g = go->u.gen;
    if (g->qlen == g->qcap) {
        g->qcap = g->qcap ? g->qcap * 2 : 4;
        g->queue = xrealloc(g->queue, g->qcap * 3 * sizeof(Value));
    }
    Value *q = &g->queue[g->qlen++ * 3];
    q[0] = V_NUM(kind);
    q[1] = v;
    q[2] = V_OBJ(p);
    if (g->qlen == 1 && g->state != GEN_RUNNING) asyncgen_drain(go);
    return V_OBJ(p);
}

// --- jobs and the event loop ---

static void report_rejections(void);

static void run_job(Job j) {
    if (j.kind == JOB_CALL) {
        Value r = call(j.fn, V_UNDEF, IS_UNDEF(j.arg) && IS_EMPTY(j.a2) ? 0 : 1, &j.arg);
        if (IS_EXC(r)) {
            R.has_exc = false;
            print_uncaught(R.exc);
            exit(1);
        }
        return;
    }
    if (j.kind == JOB_THENABLE) {
        Value res, rej;
        make_resolving(j.a2.o, &res, &rej);
        Value args[2] = {res, rej};
        Value r = call(j.fn, j.arg, 2, args);
        if (IS_EXC(r)) {
            R.has_exc = false;
            call(rej, V_UNDEF, 1, &R.exc);
        }
        return;
    }
    // a reaction
    int state = (int)j.fn.n;
    Value handler = j.a2, v = j.arg;
    Obj *child = j.a3.tag == T_OBJ ? j.a3.o : NULL;
    if (handler.tag == T_OBJ && handler.o->cls == CLS_ASYNCFN) {
        async_step(handler.o, state == 1 ? 0 : 1, v);
        return;
    }
    if (handler.tag == T_OBJ && handler.o->cls == CLS_GENERATOR) {
        asyncgen_step(handler.o, state == 1 ? 0 : 1, v);
        return;
    }
    if (!is_callable(handler)) {
        if (child) promise_settle(child, state, v);
        if (child && state == 1) {
        }
        return;
    }
    Value r = call(handler, V_UNDEF, 1, &v);
    if (!child) {
        if (IS_EXC(r)) R.has_exc = false;
        return;
    }
    if (IS_EXC(r)) {
        R.has_exc = false;
        promise_reject(child, R.exc);
    } else
        promise_resolve(child, r);
}

// process.nextTick callbacks run before promise jobs
static void run_ticks(void) {
    while (R.ticks && R.ticks->len) {
        Value fn = R.ticks->items[0];
        memmove(R.ticks->items, R.ticks->items + 1, (R.ticks->len - 1) * sizeof(Value));
        R.ticks->len--;
        Value r = call(fn, V_UNDEF, 0, NULL);
        if (IS_EXC(r)) {
            R.has_exc = false;
            print_uncaught(R.exc);
            exit(1);
        }
    }
}

static void run_jobs(void) {
    run_ticks();
    while (R.jobhead != R.jobtail) {
        Job j = R.jobs[R.jobhead];
        R.jobhead = (R.jobhead + 1) % R.jobcap;
        run_job(j);
        run_ticks();
        gc_maybe();
    }
    report_rejections();
}

static void report_rejections(void) {
    if (!R.nrej) return;
    Obj *p = R.rejections[0];
    R.nrej = 0;
    Value v = p->u.promise->result;
    fflush(stdout);
    if (v.tag == T_OBJ && v.o->cls == CLS_ERROR) print_uncaught(v);
    else {
        Str *s = inspect(v, 2, false);
        char *u = str_utf8(s, NULL);
        fprintf(stderr, "Uncaught (in promise) %s\n", u);
        free(u);
    }
    exit(1);
}

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static void run_event_loop(void) {
    run_jobs();
    for (;;) {
        // the timer due first (ties: the one set first)
        int best = -1;
        for (uint32_t i = 0; i < R.ntimers; i++) {
            Timer *t = &R.timers[i];
            if (t->cancelled) continue;
            if (best < 0 || t->when < R.timers[best].when ||
                (t->when == R.timers[best].when && t->seq < R.timers[best].seq))
                best = i;
        }
        // drop cancelled timers
        uint32_t k = 0;
        for (uint32_t i = 0; i < R.ntimers; i++) {
            if (R.timers[i].cancelled) {
                free(R.timers[i].args);
                if ((int)i == best) best = -1;
                continue;
            }
            if ((int)i == best) best = k;
            R.timers[k++] = R.timers[i];
        }
        R.ntimers = k;
        if (best < 0) break;
        Timer t = R.timers[best];
        double wait = t.when - now_ms();
        if (wait > 0) {
            fflush(stdout);
            struct timespec ts = {(time_t)(wait / 1000), (long)(fmod(wait, 1000) * 1e6)};
            nanosleep(&ts, NULL);
        }
        if (t.interval >= 0) {
            R.timers[best].when = now_ms() + (t.interval < 1 ? 1 : t.interval);
            R.timers[best].seq = R.timerseq++;
            Value *args = t.args;
            Value r = call(t.fn, V_UNDEF, t.argc, args);
            if (IS_EXC(r)) {
                R.has_exc = false;
                fflush(stdout);
                print_uncaught(R.exc);
                exit(1);
            }
        } else {
            R.timers[best] = R.timers[--R.ntimers];
            Value r = call(t.fn, V_UNDEF, t.argc, t.args);
            free(t.args);
            if (IS_EXC(r)) {
                R.has_exc = false;
                fflush(stdout);
                print_uncaught(R.exc);
                exit(1);
            }
        }
        run_jobs();
        gc_maybe();
    }
}

// --- the interpreter ---

#define RD8() (*pc++)
#define RD16() (pc += 2, (uint32_t)(pc[-2] | (uint32_t)pc[-1] << 8))
static inline uint32_t rd32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}
#define RD32() (pc += 4, rd32(pc - 4))
#define RDI32() ((int32_t)RD32())
#define PUSH(v) (*sp++ = (v))
#define POP() (*--sp)
#define TOP (sp[-1])
#define CHECK(v) do { if (IS_EXC(v)) goto exception; } while (0)

static Env *env_new(Env *parent, uint32_t n) {
    Env *e = gc_alloc(sizeof(Env) + n * sizeof(Value), GC_ENV);
    e->parent = parent;
    e->n = n;
    for (uint32_t i = 0; i < n; i++) e->v[i] = V_UNDEF;
    return e;
}

static inline Env *env_at(Env *e, uint32_t depth) {
    while (depth--) e = e->parent;
    return e;
}

static Value op_add(Value a, Value b) {
    if (a.tag == T_STR && b.tag == T_STR) {
        Str *s = str_concat(a.s, b.s);
        return s ? V_STR(s) : V_EXC;
    }
    a = to_primitive(a, 0);
    TRY(a);
    b = to_primitive(b, 0);
    TRY(b);
    if (a.tag == T_STR || b.tag == T_STR) {
        Value x = to_string(a);
        TRY(x);
        Value y = to_string(b);
        TRY(y);
        Str *s = str_concat(x.s, y.s);
        return s ? V_STR(s) : V_EXC;
    }
    bool err = false;
    double x = to_num_d(a, &err);
    if (err) return V_EXC;
    double y = to_num_d(b, &err);
    if (err) return V_EXC;
    return V_NUM(x + y);
}

static double js_fmod(double a, double b) {
    if (b != b || a != a || isinf(a) || b == 0) return NAN;
    if (isinf(b)) return a;
    if (a == 0) return a;
    double r = fmod(a, b);
    return r;
}

static double js_pow(double a, double b) {
    if (b != b) return NAN;
    if (b == 0) return 1;
    if ((a == 1 || a == -1) && isinf(b)) return NAN;
    return pow(a, b);
}

static Value op_arith(int op, Value a, Value b) {
    bool err = false;
    double x = to_num_d(a, &err);
    if (err) return V_EXC;
    double y = to_num_d(b, &err);
    if (err) return V_EXC;
    switch (op) {
    case OP_SUB: return V_NUM(x - y);
    case OP_MUL: return V_NUM(x * y);
    case OP_DIV: return V_NUM(x / y);
    case OP_MOD: return V_NUM(js_fmod(x, y));
    case OP_POW: return V_NUM(js_pow(x, y));
    case OP_BAND: return V_NUM(to_int32(x) & to_int32(y));
    case OP_BOR: return V_NUM(to_int32(x) | to_int32(y));
    case OP_BXOR: return V_NUM(to_int32(x) ^ to_int32(y));
    case OP_SHL: return V_NUM((int32_t)((uint32_t)to_int32(x) << (to_uint32(y) & 31)));
    case OP_SAR: return V_NUM(to_int32(x) >> (to_uint32(y) & 31));
    case OP_SHR: return V_NUM(to_uint32(x) >> (to_uint32(y) & 31));
    }
    return V_UNDEF;
}

// a < b: 1 true, 0 false, -1 undefined (NaN), -2 exception
static int op_less(Value a, Value b, bool left_first) {
    if (left_first) {
        a = to_primitive(a, 1);
        if (IS_EXC(a)) return -2;
        b = to_primitive(b, 1);
        if (IS_EXC(b)) return -2;
    } else {
        b = to_primitive(b, 1);
        if (IS_EXC(b)) return -2;
        a = to_primitive(a, 1);
        if (IS_EXC(a)) return -2;
    }
    if (a.tag == T_STR && b.tag == T_STR) return str_cmp(a.s, b.s) < 0;
    bool err = false;
    double x = to_num_d(a, &err);
    if (err) return -2;
    double y = to_num_d(b, &err);
    if (err) return -2;
    if (x != x || y != y) return -1;
    return x < y;
}

static Value op_compare(int op, Value a, Value b) {
    if (a.tag == T_NUM && b.tag == T_NUM) {
        switch (op) {
        case OP_LT: return V_BOOL(a.n < b.n);
        case OP_LE: return V_BOOL(a.n <= b.n);
        case OP_GT: return V_BOOL(a.n > b.n);
        default: return V_BOOL(a.n >= b.n);
        }
    }
    int r;
    switch (op) {
    case OP_LT:
        r = op_less(a, b, true);
        if (r == -2) return V_EXC;
        return V_BOOL(r == 1);
    case OP_GT:
        r = op_less(b, a, false);
        if (r == -2) return V_EXC;
        return V_BOOL(r == 1);
    case OP_LE:
        r = op_less(b, a, false);
        if (r == -2) return V_EXC;
        return V_BOOL(r == 0);
    default:
        r = op_less(a, b, true);
        if (r == -2) return V_EXC;
        return V_BOOL(r == 0);
    }
}

static Value op_instanceof(Value a, Value b) {
    if (b.tag != T_OBJ) return throw_error(E_TYPE, "Right-hand side of 'instanceof' is not an object");
    Value h = get(b, &R.sym_hasInstance->h);
    TRY(h);
    if (!IS_NULLISH(h) && !(h.tag == T_OBJ && h.o->cls == CLS_NATIVE && h.o->u.nat.magic == 0x5151)) {
        Value r = call(h, b, 1, &a);
        TRY(r);
        return V_BOOL(truthy(r));
    }
    if (!is_callable(b)) return throw_error(E_TYPE, "Right-hand side of 'instanceof' is not callable");
    while (b.o->cls == CLS_BOUND) b = b.o->u.bound.target;
    if (a.tag != T_OBJ) return V_FALSE;
    Value p = get(b, K(A_prototype));
    TRY(p);
    if (p.tag != T_OBJ) return throw_error(E_TYPE, "Function has non-object prototype in instanceof check");
    for (Obj *o = a.o->proto; o; o = o->proto)
        if (o == p.o) return V_TRUE;
    return V_FALSE;
}

static Value make_arguments(Frame *fr) {
    Obj *a = obj_new(R.ObjectProto, CLS_ARGUMENTS);
    array_reserve(a, fr->argc);
    for (uint32_t i = 0; i < fr->argc; i++) a->items[i] = fr->args[i];
    a->len = fr->argc;
    obj_add(a, K(A_length), PF_HIDDEN)->v = V_NUM(fr->argc);
    obj_add(a, &R.sym_iterator->h, PF_HIDDEN)->v = V_OBJ(R.array_values);
    return V_OBJ(a);
}

static Value copy_props(Obj *dst, Value src, Value *exclude, int nex) {
    if (IS_NULLISH(src)) return V_UNDEF;
    if (src.tag == T_STR) {
        for (uint32_t i = 0; i < src.s->len; i++) obj_define(dst, K(str_from_index(i)), str_char_at(src.s, i), PF_DEFAULT);
        return V_UNDEF;
    }
    if (src.tag != T_OBJ) return V_UNDEF;
    Value *ks;
    uint32_t n;
    own_keys(src.o, &ks, &n, true, true, true);
    for (uint32_t i = 0; i < n; i++) {
        Key k = to_key(ks[i]);
        bool skip = false;
        for (int j = 0; j < nex; j++) {
            Key ek = to_key(exclude[j]);
            if (ek == k) skip = true;
        }
        if (skip) continue;
        Value v = get(src, k);
        if (IS_EXC(v)) {
            free(ks);
            return v;
        }
        obj_define(dst, k, v, PF_DEFAULT);
    }
    free(ks);
    return V_UNDEF;
}

// The source text of the callee of the call that ends at pc, if short.
static Str *name_of_value_for_call(Frame *fr, uint8_t *pc) {
    Func *f = fr->func;
    uint32_t at = pc - f->code;
    for (uint32_t i = 0; i + 2 < f->ncalls; i += 3)
        if (f->calls[i] == at) {
            uint32_t st = f->calls[i + 1], en = f->calls[i + 2];
            if (!f->source || en <= st || en - st > 60) return NULL;
            size_t n;
            char *u = str_utf8(f->source, &n);
            Str *s = en <= n ? str_from_utf8(u + st, en - st) : NULL;
            free(u);
            if (s)
                for (uint32_t k = 0; k < s->len; k++)
                    if (s->c[k] == '\n' || s->c[k] == '(' || s->c[k] == ')') return NULL;
            return s;
        }
    return NULL;
}

static Value not_function_error(Value fn, Str *name) {
    Str *d = name ? name : to_display(fn);
    char *s = str_utf8(d, NULL);
    Value e = throw_error(E_TYPE, "%s is not a function", fn.tag == T_OBJ && !name ? "object" : s);
    free(s);
    return e;
}

// Executes frames from the top until the entry frame returns.
// mode 1: raise R.exc straight away (generator throw()/return()).
static Value tdz_error(const char *name) {
    if (!strcmp(name, "this"))
        return throw_error(E_REFERENCE, "Must call super constructor in derived class before accessing 'this' or returning from derived constructor");
    return throw_error(E_REFERENCE, "Cannot access '%s' before initialization", name);
}

static Value run(int mode) {
    Frame *fr = &R.frames[R.nframes - 1];
    uint8_t *pc = fr->pc;
    Value *base = fr->base, *sp = R.sp;
    Value *consts = fr->func->consts;
    Value thisv;
    if (mode == 1) goto exception;

#define LOAD_FRAME() do { fr = &R.frames[R.nframes - 1]; pc = fr->pc; base = fr->base; consts = fr->func->consts; } while (0)

    for (;;) {
        fr->pc = pc;
        R.sp = sp;
        int op = *pc++;
        switch (op) {
        case OP_NOP: case OP_DEBUGGER: break;
        case OP_UNDEF: PUSH(V_UNDEF); break;
        case OP_NULL: PUSH(V_NULL); break;
        case OP_TRUE: PUSH(V_TRUE); break;
        case OP_FALSE: PUSH(V_FALSE); break;
        case OP_EMPTY: PUSH(V_EMPTY); break;
        case OP_INT: PUSH(V_NUM(RDI32())); break;
        case OP_CONST: PUSH(consts[RD32()]); break;
        case OP_POP: sp--; break;
        case OP_DUP: sp[0] = sp[-1]; sp++; break;
        case OP_DUP2: sp[0] = sp[-2]; sp[1] = sp[-1]; sp += 2; break;
        case OP_SWAP: { Value t = sp[-1]; sp[-1] = sp[-2]; sp[-2] = t; break; }
        case OP_OVER: sp[0] = sp[-2]; sp++; break;
        case OP_ROT3: { Value c = sp[-1]; sp[-1] = sp[-2]; sp[-2] = sp[-3]; sp[-3] = c; break; }
        case OP_ROT4: { Value d = sp[-1]; sp[-1] = sp[-2]; sp[-2] = sp[-3]; sp[-3] = sp[-4]; sp[-4] = d; break; }
        case OP_GET_LOC: PUSH(base[RD16()]); break;
        case OP_PUT_LOC: base[RD16()] = POP(); break;
        case OP_SET_LOC: base[RD16()] = TOP; break;
        case OP_GET_LOC_CHK: {
            uint32_t s = RD16(), n = RD32();
            Value v = base[s];
            if (IS_EMPTY(v)) {
                char *u = str_utf8(consts[n].s, NULL);
                Value e = tdz_error(u);
                free(u);
                (void)e;
                goto exception;
            }
            PUSH(v);
            break;
        }
        case OP_SET_LOC_CHK: {
            uint32_t s = RD16(), n = RD32();
            if (IS_EMPTY(base[s])) {
                char *u = str_utf8(consts[n].s, NULL);
                tdz_error(u);
                free(u);
                goto exception;
            }
            base[s] = TOP;
            break;
        }
        case OP_GET_ENV: { uint32_t d = RD16(), i = RD16(); PUSH(env_at(fr->env, d)->v[i]); break; }
        case OP_PUT_ENV: { uint32_t d = RD16(), i = RD16(); env_at(fr->env, d)->v[i] = POP(); break; }
        case OP_SET_ENV: { uint32_t d = RD16(), i = RD16(); env_at(fr->env, d)->v[i] = TOP; break; }
        case OP_GET_ENV_CHK: case OP_SET_ENV_CHK: {
            uint32_t d = RD16(), i = RD16(), n = RD32();
            Env *e = env_at(fr->env, d);
            if (IS_EMPTY(e->v[i])) {
                char *u = str_utf8(consts[n].s, NULL);
                tdz_error(u);
                free(u);
                goto exception;
            }
            if (op == OP_GET_ENV_CHK) PUSH(e->v[i]);
            else e->v[i] = TOP;
            break;
        }
        case OP_GET_GLOBAL: {
            Str *name = consts[RD32()].s;
            Prop *p = obj_find(R.global, K(name));
            if (p && !(p->flags & PF_ACCESSOR)) {
                PUSH(p->v);
                break;
            }
            if (!p && !has_key(R.global, K(name))) {
                char *u = str_utf8(name, NULL);
                throw_error(E_REFERENCE, "%s is not defined", u);
                free(u);
                goto exception;
            }
            Value v = get(V_OBJ(R.global), K(name));
            CHECK(v);
            PUSH(v);
            break;
        }
        case OP_SET_GLOBAL: {
            Str *name = consts[RD32()].s;
            Value v = set(V_OBJ(R.global), K(name), TOP);
            CHECK(v);
            break;
        }
        case OP_DEF_GLOBAL: {
            Str *name = consts[RD32()].s;
            obj_define(R.global, K(name), POP(), PF_WRITE | PF_ENUM);
            break;
        }
        case OP_TYPEOF_GLOBAL: {
            Str *name = consts[RD32()].s;
            if (!has_key(R.global, K(name))) {
                PUSH(V_STR(A_undefined));
                break;
            }
            Value v = get(V_OBJ(R.global), K(name));
            CHECK(v);
            PUSH(V_STR(type_of(v)));
            break;
        }
        case OP_DEL_GLOBAL: {
            Str *name = consts[RD32()].s;
            PUSH(V_BOOL(obj_delete(R.global, K(name))));
            break;
        }
        case OP_GET_PROP: {
            Key k = K(consts[RD32()].s);
            Value o = TOP;
            if (o.tag == T_OBJ && o.o->cls == CLS_OBJECT) {
                Prop *p = obj_find(o.o, k);
                if (p && !(p->flags & PF_ACCESSOR)) {
                    TOP = p->v;
                    break;
                }
            }
            Value v = get(o, k);
            CHECK(v);
            TOP = v;
            break;
        }
        case OP_GET_PROP2: {
            Key k = K(consts[RD32()].s);
            Value v = get(TOP, k);
            CHECK(v);
            PUSH(v);
            break;
        }
        case OP_SET_PROP: {
            Key k = K(consts[RD32()].s);
            strict_set = fr->func->flags & FN_STRICT;
            Value v = set(sp[-2], k, sp[-1]);
            strict_set = false;
            CHECK(v);
            sp[-2] = sp[-1];
            sp--;
            break;
        }
        case OP_GET_ELEM: {
            Value v = get_v(sp[-2], sp[-1]);
            CHECK(v);
            sp[-2] = v;
            sp--;
            break;
        }
        case OP_GET_ELEM2: {
            Value v = get_v(sp[-2], sp[-1]);
            CHECK(v);
            sp[-1] = v;
            break;
        }
        case OP_SET_ELEM: {
            strict_set = fr->func->flags & FN_STRICT;
            Value v = set_v(sp[-3], sp[-2], sp[-1]);
            strict_set = false;
            CHECK(v);
            sp[-3] = sp[-1];
            sp -= 2;
            break;
        }
        case OP_DEL_ELEM: {
            Value v = delete_v(sp[-2], sp[-1]);
            CHECK(v);
            sp[-2] = v;
            sp--;
            break;
        }
        case OP_GET_SUPER: case OP_GET_SUPER_ELEM: {
            Key k;
            if (op == OP_GET_SUPER) k = K(consts[RD32()].s);
            else {
                k = to_key(POP());
                if (!k) goto exception;
            }
            Value recv = POP();
            Obj *home = fr->callee && fr->callee->cls == CLS_FUNCTION ? fr->callee->u.fn.home : NULL;
            if (!home) {
                throw_error(E_SYNTAX, "'super' keyword unexpected here");
                goto exception;
            }
            Value v = home->proto ? get_from(home->proto, k, recv) : V_UNDEF;
            CHECK(v);
            PUSH(v);
            break;
        }
        case OP_SET_SUPER: { pc += 4; break; }
        case OP_THIS: PUSH(fr->thisv); break;
        case OP_NEWTARGET: PUSH(fr->newtarget); break;
        case OP_CALLEE: PUSH(fr->callee ? V_OBJ(fr->callee) : V_UNDEF); break;
        case OP_ARGUMENTS: PUSH(make_arguments(fr)); break;
        case OP_REST: {
            uint32_t from = RD16();
            uint32_t n = fr->argc > from ? fr->argc - from : 0;
            Obj *a = array_new(n);
            for (uint32_t i = 0; i < n; i++) a->items[i] = fr->args[from + i];
            a->len = n;
            PUSH(V_OBJ(a));
            break;
        }
        case OP_ADD: {
            Value a = sp[-2], b = sp[-1];
            if (a.tag == T_NUM && b.tag == T_NUM) {
                sp[-2] = V_NUM(a.n + b.n);
                sp--;
                break;
            }
            Value r = op_add(a, b);
            CHECK(r);
            sp[-2] = r;
            sp--;
            break;
        }
        case OP_SUB: case OP_MUL: case OP_DIV: case OP_MOD: case OP_POW:
        case OP_BAND: case OP_BOR: case OP_BXOR: case OP_SHL: case OP_SAR: case OP_SHR: {
            Value a = sp[-2], b = sp[-1];
            if (a.tag == T_NUM && b.tag == T_NUM) {
                double x = a.n, y = b.n, r;
                switch (op) {
                case OP_SUB: r = x - y; break;
                case OP_MUL: r = x * y; break;
                case OP_DIV: r = x / y; break;
                case OP_MOD:
                    if (x >= 0 && y > 0 && x <= 2147483647.0 && y <= 2147483647.0 && x == (int32_t)x && y == (int32_t)y)
                        r = (int32_t)x % (int32_t)y;
                    else
                        r = js_fmod(x, y);
                    break;
                default: {
                    Value v = op_arith(op, a, b);
                    r = v.n;
                }
                }
                sp[-2] = V_NUM(r);
                sp--;
                break;
            }
            Value r = op_arith(op, a, b);
            CHECK(r);
            sp[-2] = r;
            sp--;
            break;
        }
        case OP_EQ: case OP_NE: {
            Value r = loose_equals(sp[-2], sp[-1]);
            CHECK(r);
            if (op == OP_NE) r.b = !r.b;
            sp[-2] = r;
            sp--;
            break;
        }
        case OP_SEQ: sp[-2] = V_BOOL(strict_equals(sp[-2], sp[-1])); sp--; break;
        case OP_SNE: sp[-2] = V_BOOL(!strict_equals(sp[-2], sp[-1])); sp--; break;
        case OP_LT: case OP_LE: case OP_GT: case OP_GE: {
            Value r = op_compare(op, sp[-2], sp[-1]);
            CHECK(r);
            sp[-2] = r;
            sp--;
            break;
        }
        case OP_INSTANCEOF: {
            Value r = op_instanceof(sp[-2], sp[-1]);
            CHECK(r);
            sp[-2] = r;
            sp--;
            break;
        }
        case OP_IN: {
            Value r = has_v(sp[-1], sp[-2]);
            CHECK(r);
            sp[-2] = r;
            sp--;
            break;
        }
        case OP_PRIVATE_IN: {
            Value o = sp[-2];
            if (o.tag != T_OBJ) {
                throw_error(E_TYPE, "Cannot use 'in' operator to search for a private field in a non-object");
                goto exception;
            }
            sp[-2] = V_BOOL(has_key(o.o, K(sp[-1].s)));
            sp--;
            break;
        }
        case OP_NEG: {
            Value v = TOP;
            if (v.tag != T_NUM) {
                v = to_number(v);
                CHECK(v);
            }
            TOP = V_NUM(-v.n);
            break;
        }
        case OP_PLUS: {
            if (TOP.tag != T_NUM) {
                Value v = to_number(TOP);
                CHECK(v);
                TOP = v;
            }
            break;
        }
        case OP_NOT: TOP = V_BOOL(!truthy(TOP)); break;
        case OP_BNOT: {
            Value v = to_number(TOP);
            CHECK(v);
            TOP = V_NUM(~to_int32(v.n));
            break;
        }
        case OP_TYPEOF: TOP = V_STR(type_of(TOP)); break;
        case OP_INC: case OP_DEC: {
            Value v = TOP;
            if (v.tag != T_NUM) {
                v = to_number(v);
                CHECK(v);
            }
            TOP = V_NUM(v.n + (op == OP_INC ? 1 : -1));
            break;
        }
        case OP_TOSTR: {
            if (TOP.tag != T_STR) {
                Value v = to_string(TOP);
                CHECK(v);
                TOP = v;
            }
            break;
        }
        case OP_TOKEY: {
            Value v = to_property_key(TOP);
            CHECK(v);
            TOP = v;
            break;
        }
        case OP_JMP: {
            int32_t off = RDI32();
            pc += off;
            if (off < 0) {
                if (R.bytes > R.threshold) {
                    fr->pc = pc;
                    R.sp = sp;
                    gc_collect();
                }
            }
            break;
        }
        case OP_JF: { int32_t off = RDI32(); Value v = POP(); if (!truthy(v)) pc += off; break; }
        case OP_JT: {
            int32_t off = RDI32();
            Value v = POP();
            if (truthy(v)) {
                pc += off;
                if (off < 0 && R.bytes > R.threshold) {
                    fr->pc = pc;
                    R.sp = sp;
                    gc_collect();
                }
            }
            break;
        }
        case OP_JF_KEEP: { int32_t off = RDI32(); if (!truthy(TOP)) pc += off; else sp--; break; }
        case OP_JT_KEEP: { int32_t off = RDI32(); if (truthy(TOP)) pc += off; else sp--; break; }
        case OP_JNN_KEEP: { int32_t off = RDI32(); if (!IS_NULLISH(TOP)) pc += off; else sp--; break; }
        case OP_JNULLISH: {
            int extra = RD8();
            int32_t off = RDI32();
            if (IS_NULLISH(TOP)) {
                sp -= 1 + extra;
                pc += off;
            }
            break;
        }
        case OP_JNOT_UNDEF: { int32_t off = RDI32(); if (!IS_UNDEF(TOP)) pc += off; else sp--; break; }
        case OP_CALL: case OP_CALL_ARR: case OP_NEW: case OP_NEW_ARR: {
            uint32_t argc;
            bool is_new = op == OP_NEW || op == OP_NEW_ARR;
            if (op == OP_CALL || op == OP_NEW) argc = RD16();
            else {
                // the arguments are in an array: spread them onto the stack
                Obj *arr = POP().o;
                argc = arr->len;
                if (!stack_ok(sp, argc + 8)) {
                    throw_error(E_RANGE, "Maximum call stack size exceeded");
                    goto exception;
                }
                for (uint32_t i = 0; i < argc; i++) PUSH(IS_EMPTY(arr->items[i]) ? V_UNDEF : arr->items[i]);
            }
            if (is_new) { // make room for this
                memmove(sp - argc + 1, sp - argc, argc * sizeof(Value));
                sp[-(int)argc] = V_UNDEF;
                sp++;
            }
            Value *args = sp - argc;
            Value fn = args[-2];
            fr->pc = pc;
            R.sp = sp;
            if (sp > R.hwm) R.hwm = sp;
            if (is_new) {
                if (!is_constructor(fn)) {
                    Str *d = to_display(fn);
                    char *s = str_utf8(d, NULL);
                    throw_error(E_TYPE, "%s is not a constructor", fn.tag == T_OBJ ? "object" : s);
                    free(s);
                    goto exception;
                }
                if (fn.o->cls == CLS_FUNCTION) {
                    Func *f = fn.o->u.fn.func;
                    Value t = V_EMPTY;
                    if (!(f->flags & FN_DERIVED)) {
                        t = ordinary_create(fn, R.ObjectProto);
                        CHECK(t);
                    }
                    args[-1] = t;
                    if (!stack_ok(sp, f->nslots + f->nparams)) {
                        throw_error(E_RANGE, "Maximum call stack size exceeded");
                        goto exception;
                    }
                    Frame *nf = push_frame(fn.o, f, t, args, argc, fn);
                    nf->ctor = 1;
                    if (R.bytes > R.threshold) gc_collect();
                    LOAD_FRAME();
                    sp = base + f->nslots;
                    break;
                }
                Value r = construct(fn, argc, args, fn);
                CHECK(r);
                sp = args - 2;
                PUSH(r);
                break;
            }
            if (fn.tag == T_OBJ && fn.o->cls == CLS_FUNCTION) {
                Func *f = fn.o->u.fn.func;
                if (!(f->flags & (FN_CLASS | FN_GENERATOR | FN_ASYNC))) {
                    if (!stack_ok(sp, f->nslots + f->nparams)) {
                        throw_error(E_RANGE, "Maximum call stack size exceeded");
                        goto exception;
                    }
                    push_frame(fn.o, f, args[-1], args, argc, V_UNDEF);
                    if (R.bytes > R.threshold) gc_collect();
                    LOAD_FRAME();
                    sp = base + f->nslots;
                    break;
                }
                if (f->flags & FN_CLASS) {
                    char *n = str_utf8(f->name, NULL);
                    throw_error(E_TYPE, "Class constructor %s cannot be invoked without 'new'", n);
                    free(n);
                    goto exception;
                }
                Value r = (f->flags & FN_GENERATOR) ? gen_create(fn.o, f, args[-1], args, argc)
                                                    : async_start(fn.o, f, args[-1], args, argc);
                CHECK(r);
                sp = args - 2;
                PUSH(r);
                break;
            }
            if (fn.tag == T_OBJ && fn.o->cls == CLS_NATIVE) {
                Value r = call_native(fn.o, args[-1], argc, args);
                CHECK(r);
                sp = args - 2;
                PUSH(r);
                break;
            }
            if (!is_callable(fn)) {
                not_function_error(fn, name_of_value_for_call(fr, pc));
                goto exception;
            }
            Value r = call(fn, args[-1], argc, args);
            CHECK(r);
            sp = args - 2;
            PUSH(r);
            break;
        }
        case OP_SUPER_CALL: case OP_SUPER_CALL_ARR: {
            uint32_t argc;
            Value *args;
            Obj *arr = NULL;
            if (op == OP_SUPER_CALL) {
                argc = RD16();
                args = sp - argc;
            } else {
                arr = sp[-1].o;
                argc = arr->len;
                args = arr->items;
            }
            Obj *callee = fr->callee;
            Value parent = callee && callee->proto ? V_OBJ(callee->proto) : V_NULL;
            if (!is_constructor(parent)) {
                throw_error(E_TYPE, "Super constructor %s of anonymous class is not a constructor", "null");
                goto exception;
            }
            if (!IS_EMPTY(fr->thisv) && 0) {
            }
            Value r = construct(parent, argc, args, fr->newtarget);
            CHECK(r);
            sp = arr ? sp - 1 : args;
            fr->thisv = r;
            if (callee && !IS_UNDEF(callee->u.fn.fields)) {
                Value x = call(callee->u.fn.fields, r, 0, NULL);
                CHECK(x);
            }
            PUSH(r);
            break;
        }
        case OP_INIT_FIELDS: {
            Obj *callee = fr->callee;
            if (callee && !IS_UNDEF(callee->u.fn.fields)) {
                Value x = call(callee->u.fn.fields, fr->thisv, 0, NULL);
                CHECK(x);
            }
            break;
        }
        case OP_CTOR_RET: {
            Value t = POP();
            Value v = TOP;
            if (v.tag != T_OBJ) {
                if (!IS_UNDEF(v)) {
                    throw_error(E_TYPE, "Derived constructors may only return object or undefined");
                    goto exception;
                }
                if (IS_EMPTY(t)) {
                    throw_error(E_REFERENCE, "Must call super constructor in derived class before accessing 'this' or returning from derived constructor");
                    goto exception;
                }
                TOP = t;
            }
        }
            // fallthrough
        case OP_RETURN: case OP_RETURN_UNDEF: {
            Value r = op == OP_RETURN_UNDEF ? V_UNDEF : POP();
            if (fr->ctor && r.tag != T_OBJ) {
                r = fr->thisv;
                if (IS_EMPTY(r)) {
                    throw_error(E_REFERENCE, "Must call super constructor in derived class before accessing 'this' or returning from derived constructor");
                    goto exception;
                }
            }
            while (R.nhandlers && R.handlers[R.nhandlers - 1].frame == R.nframes - 1) R.nhandlers--;
            Value *ret = fr->args - 2;
            R.nframes--;
            if (fr->entry) {
                R.sp = ret;
                return r;
            }
            LOAD_FRAME();
            sp = ret;
            PUSH(r);
            break;
        }
        case OP_CLOSURE: {
            Func *f = fr->func->funcs[RD32()];
            Obj *home = NULL;
            if (f->flags & FN_ARROW && fr->callee && fr->callee->cls == CLS_FUNCTION) home = fr->callee->u.fn.home;
            Obj *c = make_function(f, fr->env, home);
            if (f->flags & FN_ARROW) c->u.fn.newtarget = fr->newtarget;
            PUSH(V_OBJ(c));
            break;
        }
        case OP_CLASS: {
            Func *f = fr->func->funcs[RD32()];
            bool has_super = RD8();
            Obj *proto_parent = R.ObjectProto, *ctor_parent = R.FunctionProto;
            if (has_super) {
                Value sup = POP();
                if (sup.tag == T_NULL) proto_parent = NULL;
                else {
                    if (!is_constructor(sup)) {
                        throw_error(E_TYPE, "Class extends value %s is not a constructor or null", sup.tag == T_OBJ ? "[object]" : "undefined");
                        goto exception;
                    }
                    Value pp = get(sup, K(A_prototype));
                    CHECK(pp);
                    if (pp.tag != T_OBJ && pp.tag != T_NULL) {
                        throw_error(E_TYPE, "Class extends value does not have valid prototype property");
                        goto exception;
                    }
                    proto_parent = pp.tag == T_OBJ ? pp.o : NULL;
                    ctor_parent = sup.o;
                }
            }
            Obj *proto = obj_new(proto_parent, CLS_OBJECT);
            Obj *ctor = make_function(f, fr->env, proto);
            ctor->proto = ctor_parent;
            obj_add(ctor, K(A_prototype), 0)->v = V_OBJ(proto);
            obj_add(proto, K(A_constructor), PF_HIDDEN)->v = V_OBJ(ctor);
            PUSH(V_OBJ(ctor));
            PUSH(V_OBJ(proto));
            break;
        }
        case OP_METHOD: {
            int kind = RD8();
            bool enumerable = RD8();
            Value fn = POP(), key = POP();
            Obj *o = TOP.o;
            Key k = to_key(key);
            if (!k) goto exception;
            if (fn.o->cls == CLS_FUNCTION) fn.o->u.fn.home = o;
            set_function_name(fn, key, kind == 1 ? "get" : kind == 2 ? "set" : NULL);
            int fl = enumerable ? PF_DEFAULT : PF_HIDDEN;
            if (kind == 0) obj_define(o, k, fn, fl);
            else obj_define_accessor(o, k, kind == 1 ? fn : V_EMPTY, kind == 2 ? fn : V_EMPTY, fl & ~PF_WRITE);
            break;
        }
        case OP_SET_FIELDS: {
            Value fn = POP();
            Obj *ctor = TOP.o;
            Value proto = get(TOP, K(A_prototype));
            CHECK(proto);
            fn.o->u.fn.home = proto.o;
            ctor->u.fn.fields = fn;
            break;
        }
        case OP_CALL_INIT: {
            Value fn = POP();
            fn.o->u.fn.home = TOP.o;
            Value r = call(fn, TOP, 0, NULL);
            CHECK(r);
            break;
        }
        case OP_OBJECT: PUSH(V_OBJ(obj_plain())); break;
        case OP_ARRAY: {
            uint32_t n = RD32();
            Obj *a = array_new(n);
            if (n) memcpy(a->items, sp - n, n * sizeof(Value));
            a->len = n;
            sp -= n;
            PUSH(V_OBJ(a));
            break;
        }
        case OP_APPEND: array_push(sp[-2].o, sp[-1]); sp--; break;
        case OP_APPEND_HOLE: array_push(sp[-1].o, V_EMPTY); break;
        case OP_APPEND_SPREAD: {
            Value r = spread_into(sp[-2].o, sp[-1]);
            CHECK(r);
            sp--;
            break;
        }
        case OP_DEF_FIELD: {
            Str *name = consts[RD32()].s;
            Value v = POP();
            int fl = name->len && name->c[0] == '#' ? PF_HIDDEN : PF_DEFAULT;
            if (TOP.tag == T_OBJ) obj_define(TOP.o, K(name), v, fl);
            break;
        }
        case OP_DEF_ELEM: {
            Value v = POP(), key = POP();
            Key k = to_key(key);
            if (!k) goto exception;
            if (TOP.tag == T_OBJ) obj_define(TOP.o, k, v, PF_DEFAULT);
            break;
        }
        case OP_SET_NAME: {
            pc += 4;
            set_function_name(sp[-1], sp[-2], NULL);
            break;
        }
        case OP_COPY_PROPS: {
            Value r = copy_props(sp[-2].o, sp[-1], NULL, 0);
            CHECK(r);
            sp--;
            break;
        }
        case OP_REST_PROPS: {
            uint32_t n = RD16();
            Value src = sp[-(int)n - 1];
            Obj *o = obj_plain();
            Value r = copy_props(o, src, sp - n, n);
            CHECK(r);
            sp -= n + 1;
            PUSH(V_OBJ(o));
            break;
        }
        case OP_SET_PROTO_LIT: {
            Value p = POP();
            if (p.tag == T_OBJ) TOP.o->proto = p.o;
            else if (p.tag == T_NULL) TOP.o->proto = NULL;
            break;
        }
        case OP_TEMPLATE: {
            uint32_t n = RD16();
            Obj *strs = array_new(n), *raw = array_new(n);
            for (uint32_t i = 0; i < n; i++) {
                strs->items[i] = sp[-(int)(2 * n) + 2 * (int)i];
                raw->items[i] = sp[-(int)(2 * n) + 2 * (int)i + 1];
            }
            strs->len = raw->len = n;
            raw->frozen = 1;
            raw->extensible = 0;
            obj_add(strs, K(A_raw), 0)->v = V_OBJ(raw);
            strs->frozen = 1;
            strs->extensible = 0;
            sp -= 2 * n;
            PUSH(V_OBJ(strs));
            break;
        }
        case OP_THROW:
            R.exc = POP();
            R.has_exc = true;
            goto exception;
        case OP_THROW_ERR: {
            int type = RD8();
            Str *msg = consts[RD32()].s;
            throw_value(V_OBJ(make_error(type, msg)));
            goto exception;
        }
        case OP_TRY: {
            int32_t off = RDI32();
            int kind = RD8();
            if (R.nhandlers == R.caphandlers) {
                R.caphandlers = R.caphandlers ? R.caphandlers * 2 : 64;
                R.handlers = xrealloc(R.handlers, R.caphandlers * sizeof(Handler));
            }
            Handler *h = &R.handlers[R.nhandlers++];
            h->frame = R.nframes - 1;
            h->catch_pc = (pc - 1 + off) - fr->func->code;
            h->sp = sp - base;
            h->env = fr->env;
            h->kind = kind;
            break;
        }
        case OP_END_TRY: R.nhandlers--; break;
        case OP_PUSH_ENV: fr->env = env_new(fr->env, RD16()); break;
        case OP_POP_ENV: fr->env = fr->env->parent; break;
        case OP_COPY_ENV: {
            Env *e = fr->env, *c = env_new(e->parent, e->n);
            memcpy(c->v, e->v, e->n * sizeof(Value));
            fr->env = c;
            break;
        }
        case OP_GET_ITER: case OP_GET_ASYNC_ITER: {
            Value next;
            Value it = get_iterator_pair(TOP, &next, op == OP_GET_ASYNC_ITER);
            CHECK(it);
            TOP = it;
            PUSH(next);
            break;
        }
        case OP_FOR_OF: {
            uint32_t s = RD16();
            int32_t off = RDI32();
            Value it = base[s], next = base[s + 1];
            if (IS_EMPTY(next)) {
                Value v;
                if (!native_iter_step(it.o, &v)) {
                    pc += off;
                    break;
                }
                CHECK(v);
                PUSH(v);
            } else {
                bool done;
                Value v = iter_step(it, next, &done);
                CHECK(v);
                if (done) {
                    pc += off;
                    break;
                }
                PUSH(v);
            }
            if (R.bytes > R.threshold) gc_collect();
            break;
        }
        case OP_ITER_CLOSE: {
            uint32_t s = RD16();
            if (!IS_EMPTY(base[s + 1])) iter_close(base[s]);
            break;
        }
        case OP_ITER_CALL_NEXT: {
            uint32_t s = RD16();
            Value r;
            if (IS_EMPTY(base[s + 1])) {
                Value v;
                bool more = native_iter_step(base[s].o, &v);
                CHECK(v);
                r = make_iter_result(more ? v : V_UNDEF, !more);
            } else
                r = call(base[s + 1], base[s], 0, NULL);
            CHECK(r);
            PUSH(r);
            break;
        }
        case OP_ITER_RESULT: {
            int32_t off = RDI32();
            Value r = POP();
            if (r.tag != T_OBJ) {
                throw_error(E_TYPE, "Iterator result is not an object");
                goto exception;
            }
            Value d = get(r, K(A_done));
            CHECK(d);
            if (truthy(d)) {
                pc += off;
                break;
            }
            Value v = get(r, K(A_value));
            CHECK(v);
            PUSH(v);
            break;
        }
        case OP_ITER_VALUE: {
            uint32_t s = RD16();
            if (truthy(base[s + 2])) {
                PUSH(V_UNDEF);
                break;
            }
            bool done;
            Value v = iter_step(base[s], base[s + 1], &done);
            if (IS_EXC(v)) {
                base[s + 2] = V_TRUE;
                goto exception;
            }
            if (done) base[s + 2] = V_TRUE;
            PUSH(v);
            break;
        }
        case OP_ITER_REST: {
            uint32_t s = RD16();
            Obj *a = array_new(0);
            PUSH(V_OBJ(a));
            while (!truthy(base[s + 2])) {
                bool done;
                Value v = iter_step(base[s], base[s + 1], &done);
                if (IS_EXC(v)) {
                    base[s + 2] = V_TRUE;
                    goto exception;
                }
                if (done) base[s + 2] = V_TRUE;
                else array_push(a, v);
            }
            break;
        }
        case OP_ITER_CLOSE_IF: {
            uint32_t s = RD16();
            if (!truthy(base[s + 2]) && !IS_EMPTY(base[s + 1])) iter_close(base[s]);
            break;
        }
        case OP_FOR_IN: {
            Value e = for_in_start(TOP);
            CHECK(e);
            TOP = e;
            break;
        }
        case OP_FOR_IN_NEXT: {
            uint32_t s = RD16();
            int32_t off = RDI32();
            Obj *e = base[s].o;
            bool found = false;
            while (e->u.forin.i < e->u.forin.n) {
                Value k = e->u.forin.keys[e->u.forin.i++];
                if (e->u.forin.obj.tag == T_OBJ && !has_key(e->u.forin.obj.o, K(k.s))) continue;
                PUSH(k);
                found = true;
                break;
            }
            if (!found) pc += off;
            break;
        }
        case OP_YIELD: case OP_AWAIT: {
            Value v = POP();
            if (!fr->gen) {
                if (op == OP_AWAIT) {
                    // await outside an async context (shouldn't compile); treat as identity
                    PUSH(v);
                    break;
                }
            }
            Gen *g = fr->gen->u.gen;
            if (op == OP_YIELD && g->async && 0) {
            }
            save_frame(g, fr, sp, pc);
            Value *ret = fr->args - 2;
            R.nframes--;
            R.sp = ret;
            R.suspend = op == OP_YIELD ? SUSP_YIELD : SUSP_AWAIT;
            return v;
        }
        case OP_YIELD_STAR_NEXT: {
            uint32_t s = RD16();
            int32_t off = RDI32();
            Value recv = POP();
            Value r;
            if (IS_EMPTY(base[s + 1])) {
                Value v;
                bool more = native_iter_step(base[s].o, &v);
                CHECK(v);
                r = make_iter_result(more ? v : V_UNDEF, !more);
            } else
                r = call(base[s + 1], base[s], 1, &recv);
            CHECK(r);
            if (r.tag != T_OBJ) {
                throw_error(E_TYPE, "Iterator result is not an object");
                goto exception;
            }
            Value d = get(r, K(A_done));
            CHECK(d);
            Value v = get(r, K(A_value));
            CHECK(v);
            PUSH(v);
            if (truthy(d)) pc += off;
            break;
        }
        case OP_ASYNC_YIELD_FIX: break;
        case OP_REGEXP: {
            Str *src = consts[RD32()].s, *flags = consts[RD32()].s;
            Value args[2] = {V_STR(src), V_STR(flags)};
            Value r = construct(get(V_OBJ(R.global), key_c("RegExp")), 2, args, get(V_OBJ(R.global), key_c("RegExp")));
            CHECK(r);
            PUSH(r);
            break;
        }
        case OP_REQ_COERCIBLE:
            if (IS_NULLISH(TOP)) {
                throw_error(E_TYPE, "Cannot destructure '%s' as it is %s.", TOP.tag == T_NULL ? "null" : "undefined",
                            TOP.tag == T_NULL ? "null" : "undefined");
                goto exception;
            }
            break;
        case OP_IMPORT: {
            Value spec = POP();
            Obj *p = promise_new();
            Value s = to_string(spec);
            char *u = IS_EXC(s) ? NULL : str_utf8(s.s, NULL);
            promise_reject(p, V_OBJ(make_error(E_ERROR, str_c("import() of modules is not supported"))));
            p->u.promise->handled = 0;
            free(u);
            PUSH(V_OBJ(p));
            break;
        }
        default:
            fprintf(stderr, "js: bad opcode %d\n", op);
            abort();
        }
        continue;

    exception:
        // find a handler: in this frame, or unwind
        for (;;) {
            bool retsig = R.exc.tag == T_OBJ && R.exc.o == R.retsig;
            uint32_t fi = R.nframes - 1;
            bool handled = false;
            while (R.nhandlers && R.handlers[R.nhandlers - 1].frame == fi) {
                Handler h = R.handlers[--R.nhandlers];
                if (retsig && h.kind == 0) continue;
                fr = &R.frames[fi];
                base = fr->base;
                consts = fr->func->consts;
                sp = base + h.sp;
                fr->env = h.env;
                pc = fr->func->code + h.catch_pc;
                *sp++ = R.exc;
                R.has_exc = false;
                handled = true;
                break;
            }
            if (handled) break;
            Frame *dead = &R.frames[fi];
            Value *ret = dead->args - 2;
            R.nframes--;
            if (dead->entry) {
                R.sp = ret;
                return V_EXC;
            }
            LOAD_FRAME();
            sp = ret;
        }
        (void)thisv;
    }
}

// Runs a compiled script as the program.
static Value run_script(Func *f) {
    Obj *main = make_function(f, NULL, NULL);
    if (f->flags & FN_ASYNC) {
        Value *sp = R.sp;
        sp[0] = V_OBJ(main);
        sp[1] = V_UNDEF;
        R.sp = sp + 2;
        Value p = async_start(main, f, V_UNDEF, sp + 2, 0);
        R.sp = sp;
        return p;
    }
    return call(V_OBJ(main), V_UNDEF, 0, NULL);
}
