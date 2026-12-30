// lisp_obj.h: constructors, symbols and the symbol table.

static Symbol nil_sym;
Obj nil_obj = {.type = T_SYMBOL, .u.sym = &nil_sym};

static V cons(V a, V b) {
    V c = alloc(T_CONS);
    CAR(c) = a;
    CDR(c) = b;
    return c;
}

static V list(int n, ...) {
    V items[16];
    va_list ap;
    va_start(ap, n);
    for (int i = 0; i < n; i++) items[i] = va_arg(ap, V);
    va_end(ap);
    V l = NIL;
    for (int i = n - 1; i >= 0; i--) l = cons(items[i], l);
    return l;
}

static V make_string(const char *s, size_t n) {
    V v = alloc(T_STRING);
    v->u.str.s = xmalloc(n + 1);
    if (s) memcpy(v->u.str.s, s, n);
    else memset(v->u.str.s, ' ', n);
    v->u.str.s[n] = 0;
    v->u.str.len = n;
    v->u.str.cap = n + 1;
    return v;
}
static V mkstr(const char *s) { return make_string(s, strlen(s)); }

static void str_push(V s, int c) {
    if (s->u.str.len + 2 > s->u.str.cap) {
        s->u.str.cap = s->u.str.cap * 2 + 16;
        s->u.str.s = xrealloc(s->u.str.s, s->u.str.cap);
    }
    s->u.str.s[s->u.str.len++] = (char)c;
    s->u.str.s[s->u.str.len] = 0;
}
static void str_append(V s, const char *p, size_t n) {
    if (s->u.str.len + n + 1 > s->u.str.cap) {
        s->u.str.cap = (s->u.str.len + n) * 2 + 16;
        s->u.str.s = xrealloc(s->u.str.s, s->u.str.cap);
    }
    memcpy(s->u.str.s + s->u.str.len, p, n);
    s->u.str.len += n;
    s->u.str.s[s->u.str.len] = 0;
}
// An empty adjustable string with a fill pointer (string-output streams).
static V make_buffer(void) {
    V s = make_string("", 0);
    s->flags |= F_ADJUSTABLE | F_FILLPTR;
    return s;
}

static V make_vector(size_t n, V init) {
    V v = alloc(T_VECTOR);
    v->u.vec.items = xmalloc((n ? n : 1) * sizeof(V));
    for (size_t i = 0; i < n; i++) v->u.vec.items[i] = init;
    v->u.vec.len = n;
    v->u.vec.cap = n;
    return v;
}
static void vec_push(V v, V x) {
    if (v->u.vec.len >= v->u.vec.cap) {
        size_t nc = v->u.vec.cap * 2 + 8;
        v->u.vec.items = xrealloc(v->u.vec.items, nc * sizeof(V));
        for (size_t i = v->u.vec.cap; i < nc; i++) v->u.vec.items[i] = NIL;
        v->u.vec.cap = nc;
    }
    v->u.vec.items[v->u.vec.len++] = x;
}

static V make_float(double d) {
    V v = alloc(T_FLOAT);
    v->u.num = d;
    return v;
}

static V make_builtin(const char *name, cfn_t f, int min, int max) {
    V b = alloc(T_BUILTIN);
    b->u.bi.f = f;
    b->u.bi.name = name ? intern(name) : NIL;
    b->u.bi.min = min;
    b->u.bi.max = max;
    return b;
}

static V make_closure(V code, V venv, V fenv, V name) {
    V c = alloc(T_CLOSURE);
    c->u.fn.code = code;
    c->u.fn.env = (venv == NIL && fenv == NIL) ? NIL : cons(venv, fenv);
    c->u.fn.name = name;
    return c;
}

// ---------- symbols ----------
static V *symtab;
static size_t symtab_n, symtab_cap;

static uint64_t hash_bytes(const char *s, size_t n) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) h = (h ^ (unsigned char)s[i]) * 1099511628211ull;
    return h;
}

static V make_symbol(V name) {
    V s = alloc(T_SYMBOL);
    Symbol *y = xmalloc(sizeof *y);
    memset(y, 0, sizeof *y);
    y->name = name;
    y->value = UNBOUND;
    y->fn = UNBOUND;
    y->plist = NIL;
    y->setf = NIL;
    y->cls = NIL;
    y->type = NIL;
    s->u.sym = y;
    return s;
}

static void symtab_insert(V sym) {
    if ((symtab_n + 1) * 2 > symtab_cap) {
        size_t oc = symtab_cap;
        V *old = symtab;
        symtab_cap = oc ? oc * 2 : 4096;
        symtab = calloc(symtab_cap, sizeof(V));
        symtab_n = 0;
        for (size_t i = 0; i < oc; i++)
            if (old[i]) symtab_insert(old[i]);
        free(old);
    }
    V name = SYM(sym)->name;
    // keywords and ordinary symbols share the table: keywords hash with a ':'
    uint64_t h = hash_bytes(name->u.str.s, name->u.str.len) ^ ((SYM(sym)->flags & SYM_KEYWORD) ? 0x9e37 : 0);
    size_t i = h & (symtab_cap - 1);
    while (symtab[i]) i = (i + 1) & (symtab_cap - 1);
    symtab[i] = sym;
    symtab_n++;
    SYM(sym)->interned = 1;
}

static V find_symbol(const char *s, size_t n, bool kw) {
    if (!symtab_cap) return NULL;
    uint64_t h = hash_bytes(s, n) ^ (kw ? 0x9e37 : 0);
    size_t i = h & (symtab_cap - 1);
    while (symtab[i]) {
        V y = symtab[i];
        V nm = SYM(y)->name;
        if (nm->u.str.len == n && !memcmp(nm->u.str.s, s, n) && !!(SYM(y)->flags & SYM_KEYWORD) == kw) return y;
        i = (i + 1) & (symtab_cap - 1);
    }
    return NULL;
}

static V intern_n(const char *s, size_t n, bool kw) {
    if (!kw && n == 3 && !memcmp(s, "NIL", 3)) return NIL;
    V y = find_symbol(s, n, kw);
    if (y) return y;
    y = make_symbol(make_string(s, n));
    if (kw) {
        SYM(y)->flags |= SYM_KEYWORD | SYM_CONSTANT;
        SYM(y)->value = y;
    }
    symtab_insert(y);
    return y;
}
static V intern(const char *name) { return intern_n(name, strlen(name), false); }
static V intern_kw(const char *name) { return intern_n(name, strlen(name), true); }

static void mark_symtab(void) {
    for (size_t i = 0; i < symtab_cap; i++)
        if (symtab[i]) mpush(symtab[i]);
}

static void defconst(const char *name, V value) {
    V s = intern(name);
    SYM(s)->value = value;
    SYM(s)->flags |= SYM_CONSTANT | SYM_SPECIAL;
}
static V defvar(const char *name, V value) {
    V s = intern(name);
    SYM(s)->value = value;
    SYM(s)->flags |= SYM_SPECIAL;
    return s;
}

static V symbol_function(V sym) {
    V f = SYM(sym)->fn;
    if (f == UNBOUND || f->type == T_MACRO) {
        V c = make_condition("UNDEFINED-FUNCTION", list(2, intern_kw("NAME"), sym));
        signal_error(c);
    }
    return f;
}
