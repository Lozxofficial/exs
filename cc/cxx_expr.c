// C++ part 2: expressions, overload resolution, object lifetimes, and the
// statements that construct and destroy objects.
#include "cxx.h"

static bool tok_is(Token *tok, const char *s) { return tok->len == (int)strlen(s) && !memcmp(tok->loc, s, tok->len); }

static Class *class_of(Type *ty) {
    if (!ty) return NULL;
    if (ty->kind == TY_REF) ty = ty->base;
    return (ty->kind == TY_STRUCT || ty->kind == TY_UNION) ? ty->cls : NULL;
}

static Type *own_params(Obj *fn) { return fn->is_method ? fn->ty->params->next : fn->ty->params; }

static int count_args(Node *args) {
    int n = 0;
    for (Node *a = args; a; a = a->next) n++;
    return n;
}

static bool is_lvalue(Node *n) {
    switch (n->kind) {
    case ND_VAR:
        return !n->var->is_function;
    case ND_DEREF:
        return true;
    case ND_MEMBER:
        return is_lvalue(n->lhs);
    case ND_COMMA:
        return is_lvalue(n->rhs);
    case ND_ASSIGN:
        return true;
    default:
        return false;
    }
}

// A reference-typed expression stands for the object it refers to.
static Node *deref_ref(Node *n) {
    add_type(n);
    if (n->ty->kind != TY_REF) return n;
    bool rv = n->ty->is_rvref;
    Node *d = new_unary(ND_DEREF, n, n->tok);
    add_type(d);
    d->is_xvalue = rv;
    return d;
}

static Node *nonnull_tok(Node *n, Token *tok) {
    if (!n->tok) n->tok = tok;
    return n;
}

Obj *c_function(const char *name, Type *ret, Type *p1, Type *p2) {
    VarScope *vs = hashmap_get(&file_scope->vars, (char *)name);
    if (vs && vs->var && vs->var->is_function) return vs->var;
    Type *fty = func_type(ret);
    if (p1) {
        fty->params = copy_type(p1);
        fty->params->next = NULL;
        if (p2) {
            fty->params->next = copy_type(p2);
            fty->params->next->next = NULL;
        }
    }
    Obj *fn = new_global_obj((char *)name, fty);
    fn->is_function = true;
    fn->is_definition = false;
    fn->is_extern_c = true;
    if (!vs) {
        vs = xcalloc(1, sizeof(VarScope));
        hashmap_put(&file_scope->vars, (char *)name, vs);
    }
    if (!vs->var) vs->var = fn;
    return fn;
}

static Node *call_c(Obj *fn, Node *a1, Node *a2, Token *tok) {
    mark_referenced(fn);
    Node head = {0}, *cur = &head;
    Type *p = fn->ty->params;
    if (a1) {
        cur = cur->next = pass_arg(a1, p);
        if (p) p = p->next;
    }
    if (a2) cur = cur->next = pass_arg(a2, p);
    return make_call(new_var_node(fn, tok), head.next, tok);
}

static Node *expr_stmt_of(Node *e) {
    Node *n = new_unary(ND_EXPR_STMT, e, e->tok);
    return n;
}

static Node *block_of(Node *list, Token *tok) {
    Node *b = new_node(ND_BLOCK, tok);
    b->body = list;
    return b;
}

static Node *comma(Node *a, Node *b, Token *tok) {
    if (!a) return b;
    if (!b) return a;
    return new_binary(ND_COMMA, a, b, tok);
}

// Keep the value of an expression in a fresh local, so it may be used twice.
static Obj *stash(Node *e, Node **init, Token *tok) {
    add_type(e);
    Obj *v = new_anon_lvar(e->ty);
    *init = new_binary(ND_ASSIGN, new_var_node(v, tok), e, tok);
    return v;
}

static bool simple_addr(Node *a) {
    if (a->kind == ND_VAR) return true;
    if (a->kind == ND_ADDR && a->lhs->kind == ND_VAR) return true;
    if (a->kind == ND_CAST) return simple_addr(a->lhs);
    return false;
}

Node *addr_of(Node *e, Token *tok) {
    add_type(e);
    if (e->kind == ND_DEREF) {
        Node *p = e->lhs;
        add_type(p);
        if (p->ty->kind == TY_REF) return new_cast(p, pointer_to(p->ty->base));
        return p;
    }
    if (is_lvalue(e) || is_class(e->ty) || e->ty->kind == TY_ARRAY) {
        Node *n = new_unary(ND_ADDR, e, tok);
        add_type(n);
        return n;
    }
    // a scalar rvalue: materialize it
    Obj *v = new_anon_lvar(e->ty);
    Node *n = comma(new_binary(ND_ASSIGN, new_var_node(v, tok), e, tok), new_unary(ND_ADDR, new_var_node(v, tok), tok), tok);
    add_type(n);
    return n;
}

// --- `this` ---

static Obj *this_var(void) {
    if (!current_fn) return NULL;
    for (Obj *v = current_fn->params; v; v = v->next)
        if (v->name && !strcmp(v->name, "this")) return v;
    // while the parameters are being created
    Token *t = synth_ident("this", NULL);
    VarScope *vs = find_var_in(scope, t);
    for (Scope *sc = scope; sc && !vs; sc = sc->parent) vs = find_var_in(sc, t);
    return vs && vs->var && vs->var->is_local ? vs->var : NULL;
}

Node *new_this_node(Token *tok) {
    Obj *v = this_var();
    if (!v) error_tok(tok, "'this' outside a member function");
    return new_var_node(v, tok);
}

Node *member_of_this(Member *mem, Class *cls, Token *tok) {
    (void)mem;
    (void)cls;
    Node *n = struct_ref(new_unary(ND_DEREF, new_this_node(tok), tok), tok);
    return deref_ref(n);
}

// --- object lifetimes ---

typedef struct {
    Obj *var;
    Node *addr; // or an address to destroy through
    Type *ty;
} Cleanup;

static Cleanup *cleanups;
static int ncleanups, capcleanups;
static int *marks;
static int nmarks, capmarks;
int fn_cleanup_base;

static Obj **temps;
static int ntemps, captemps;

static bool type_has_dtor(Type *ty) {
    while (ty->kind == TY_ARRAY) ty = ty->base;
    return ty->cls && class_dtor(ty->cls);
}

void cleanup_push(void) {
    if (nmarks == capmarks) marks = realloc(marks, sizeof(int) * (capmarks = capmarks ? capmarks * 2 : 32));
    marks[nmarks++] = ncleanups;
}

void cleanup_register(Obj *var) {
    if (!type_has_dtor(var->ty)) return;
    if (ncleanups == capcleanups) cleanups = realloc(cleanups, sizeof(Cleanup) * (capcleanups = capcleanups ? capcleanups * 2 : 32));
    cleanups[ncleanups++] = (Cleanup){var, NULL, var->ty};
}

int cleanup_depth(void) { return ncleanups; }

static Node *cleanup_code(int from, Token *tok) {
    Node head = {0}, *cur = &head;
    for (int i = ncleanups - 1; i >= from; i--) {
        Cleanup *c = &cleanups[i];
        Node *addr = c->addr ? c->addr : new_unary(ND_ADDR, new_var_node(c->var, tok), tok);
        Node *d = destroy(addr, c->ty, tok);
        if (d) cur = cur->next = expr_stmt_of(nonnull_tok(d, tok));
    }
    return head.next;
}

Node *cleanup_pop(Node *block) {
    int m = marks[--nmarks];
    if (ncleanups > m) {
        Node *code = cleanup_code(m, block->tok);
        if (code) {
            Node **p = &block->body;
            while (*p) p = &(*p)->next;
            *p = code;
        }
    }
    ncleanups = m;
    return block;
}

Node *cleanup_jump(Node *jump, int depth) {
    if (ncleanups <= depth) return jump;
    Node *code = cleanup_code(depth, jump->tok);
    if (!code) return jump;
    Node *last = code;
    while (last->next) last = last->next;
    last->next = jump;
    return block_of(code, jump->tok);
}

int temps_mark(void) { return ntemps; }

void temps_register(Obj *var) {
    if (!type_has_dtor(var->ty)) return;
    if (ntemps == captemps) temps = realloc(temps, sizeof(Obj *) * (captemps = captemps ? captemps * 2 : 32));
    temps[ntemps++] = var;
}

bool temps_release(Obj *var) {
    for (int i = ntemps - 1; i >= 0; i--)
        if (temps[i] == var) {
            memmove(&temps[i], &temps[i + 1], sizeof(Obj *) * (ntemps - i - 1));
            ntemps--;
            return true;
        }
    return false;
}

Node *full_expr(Node *e, int mark) {
    if (!e || ntemps <= mark) {
        if (ntemps > mark) ntemps = mark;
        return e;
    }
    add_type(e);
    Node *code = NULL;
    for (int i = ntemps - 1; i >= mark; i--) {
        Node *d = destroy(new_unary(ND_ADDR, new_var_node(temps[i], e->tok), e->tok), temps[i]->ty, e->tok);
        if (d) code = comma(code, d, e->tok);
    }
    ntemps = mark;
    if (!code) return e;
    Node *n = new_node(ND_CLEANUP_EXPR, e->tok);
    n->lhs = e;
    n->cleanup = code;
    add_type(n);
    return n;
}

// The temporary object an expression's value is, if it is one we own.
static Obj *temp_of(Node *e) {
    if (e->kind == ND_FUNCALL && e->ret_buffer) return e->ret_buffer;
    if (e->kind == ND_COMMA) return temp_of(e->rhs);
    if (e->kind == ND_VAR && e->var->is_local && !*e->var->name) return e->var;
    if (e->kind == ND_CLEANUP_EXPR) return temp_of(e->lhs);
    return NULL;
}

static bool owned_temp(Node *e) {
    Obj *t = temp_of(e);
    if (!t) return false;
    for (int i = ntemps - 1; i >= 0; i--)
        if (temps[i] == t) return true;
    return false;
}

// Take ownership of a temporary class object (or return false when the value is not one).
static bool take_temp(Node *e) {
    Obj *t = temp_of(e);
    return t && temps_release(t);
}

// --- conversions ---

static bool derives_from(Class *d, Class *b) {
    if (!d || !b) return false;
    if (d == b) return true;
    int off;
    return find_base(d, b, &off) != NULL;
}

static Node *ptr_to_base(Node *p, Class *from, Class *to, Token *tok) {
    if (from == to) return p;
    int off = 0;
    find_base(from, to, &off);
    Node *n = p;
    if (off) n = new_add(new_cast(p, pointer_to(ty_char)), new_long(off, tok), tok);
    return new_cast(n, pointer_to(to->ty));
}

static Obj *conversion_op(Class *cls, Type *want) {
    Obj *best = NULL;
    for (Obj *f = globals; f; f = f->next) {
        if (!f->is_function || f->cls != cls || strncmp(f->name, "operator ", 9)) continue;
        if (strstr(f->name, "operator new") == f->name || strstr(f->name, "operator delete") == f->name) continue;
        Type *rt = f->ty->return_ty;
        if (want && same_type(unqual(rt), unqual(want))) return f;
        if (!best) best = f;
        if (want && want->kind == TY_BOOL && rt->kind == TY_BOOL) best = f;
    }
    if (!best && cls->nbases)
        for (int i = 0; i < cls->nbases && !best; i++) best = conversion_op(cls->bases[i], want);
    return best;
}

static Node *call_method(Obj *fn, Node *obj, Node *args, Token *tok) {
    return call_function(fn, addr_of(obj, tok), args, tok);
}

Node *to_bool(Node *e) {
    add_type(e);
    Class *c = class_of(e->ty);
    if (c) {
        Obj *op = conversion_op(c, ty_bool);
        if (!op) error_tok(e->tok, "'%s' cannot be used as a condition", c->name);
        return call_method(op, e, NULL, e->tok);
    }
    return e;
}

static Node *make_temp_object(Type *ty, Node *args, Token *tok);

Node *convert_to(Node *e, Type *ty, Token *tok) {
    add_type(e);
    Type *et = e->ty;
    Class *tc = class_of(ty), *ec = class_of(et);
    if (ty->kind == TY_REF) return bind_ref(ty, e, tok);
    if (tc) {
        if (ec && derives_from(ec, tc)) {
            if (ec == tc) return e;
            Node *n = new_unary(ND_DEREF, ptr_to_base(addr_of(e, tok), ec, tc, tok), tok);
            return n;
        }
        Node *a = e;
        a->next = NULL;
        return make_temp_object(ty, a, tok);
    }
    if (ec) {
        Obj *op = conversion_op(ec, ty);
        if (!op) error_tok(tok, "cannot convert '%s' to '%s'", type_str(et), type_str(ty));
        Node *c = call_method(op, e, NULL, tok);
        add_type(c);
        if (ty->kind == TY_VOID) return c;
        return new_cast(deref_ref(c), ty);
    }
    if (ty->kind == TY_PTR && et->kind == TY_PTR && class_of(ty->base) && class_of(et->base) &&
        class_of(et->base) != class_of(ty->base) && derives_from(class_of(et->base), class_of(ty->base)))
        return ptr_to_base(e, class_of(et->base), class_of(ty->base), tok);
    if (ty->kind == TY_VOID) return e;
    if (ty->kind == TY_STRUCT || ty->kind == TY_UNION) return e;
    return new_cast(e, ty);
}

// A reference bound to e: the address (as a pointer), materializing a temporary if needed.
Node *bind_ref(Type *ref, Node *e, Token *tok) {
    Type *base = ref->base;
    add_type(e);
    Type *et = e->ty;
    Class *bc = class_of(base), *ec = class_of(et);
    if (bc && ec && derives_from(ec, bc)) return ptr_to_base(addr_of(e, tok), ec, bc, tok);
    if (!bc && !ec && (same_type(unqual(et), unqual(base)) || (et->kind == TY_ARRAY && base->kind == TY_ARRAY)) &&
        is_lvalue(e))
        return new_cast(addr_of(e, tok), pointer_to(base));
    if (base->kind == TY_FUNC && et->kind == TY_FUNC) return new_cast(new_unary(ND_ADDR, e, tok), pointer_to(base));
    // a temporary of the referenced type
    if (bc) {
        Node *t = convert_to(e, unqual(base), tok);
        return addr_of(t, tok);
    }
    Obj *v = new_anon_lvar(unqual(base));
    Node *n = comma(new_binary(ND_ASSIGN, new_var_node(v, tok), convert_to(e, unqual(base), tok), tok),
                    new_unary(ND_ADDR, new_var_node(v, tok), tok), tok);
    return new_cast(n, pointer_to(base));
}

// --- overload resolution ---

static int conv_depth;

static bool is_null_const(Node *a) {
    if (a->ty->kind == TY_NULLPTR) return true;
    if (a->kind == ND_NUM && is_integer(a->ty) && a->val == 0) return true;
    if (a->kind == ND_CAST) return is_null_const(a->lhs) && is_integer(a->lhs->ty);
    return false;
}

static bool has_converting_ctor(Class *cls, Node *a);

// How well an argument converts to a parameter: 0 exact, 1 promotion, 2 conversion, 3 user-defined, -1 not at all.
static int value_rank(Node *a, Type *p) {
    Type *at = a->ty;
    Class *pc = class_of(p), *ac = class_of(at);
    if (pc) {
        if (ac == pc) return 0;
        if (ac && derives_from(ac, pc)) return 2;
        if (conv_depth == 0 && has_converting_ctor(pc, a)) return 3;
        return -1;
    }
    if (ac) {
        if (conv_depth > 0) return -1;
        Obj *op = conversion_op(ac, p);
        if (!op) return -1;
        Type *rt = op->ty->return_ty;
        if (same_type(unqual(rt), unqual(p))) return 3;
        if (is_numeric(rt) && is_numeric(p)) return 4;
        return -1;
    }
    if (p->kind == TY_STRUCT || p->kind == TY_UNION) return same_type(at, p) ? 0 : -1;
    if (same_type(unqual(at), unqual(p))) return 0;
    if (p->kind == TY_PTR) {
        if (at->kind == TY_FUNC) return same_type(at, p->base) ? 0 : -1;
        if (at->kind == TY_ARRAY || at->kind == TY_PTR) {
            Type *ab = at->base, *pb = p->base;
            if (same_type(unqual(ab), unqual(pb))) return (ab->is_const && !pb->is_const) ? -1 : (ab->is_const == pb->is_const ? 0 : 1);
            if (pb->kind == TY_VOID) return (ab->is_const && !pb->is_const) ? -1 : 2;
            if (class_of(ab) && class_of(pb) && derives_from(class_of(ab), class_of(pb))) return 2;
            if (at->kind == TY_PTR && ab->kind == TY_FUNC && pb->kind == TY_FUNC && same_type(ab, pb)) return 0;
            return -1;
        }
        if (is_null_const(a)) return 2;
        return -1;
    }
    if (at->kind == TY_NULLPTR) return p->kind == TY_BOOL ? 2 : -1;
    if (p->kind == TY_BOOL) return (is_numeric(at) || at->kind == TY_PTR || at->kind == TY_ARRAY) ? 2 : -1;
    if (at->kind == TY_ENUM && at->scoped_enum) return -1;
    if (p->kind == TY_ENUM) return -1;
    if (is_numeric(at) && is_numeric(p)) {
        bool small = is_integer(at) && (at->size < 4 || at->kind == TY_BOOL || at->kind == TY_ENUM);
        if (small && p->kind == TY_INT && !p->is_unsigned) return 1;
        if (at->kind == TY_FLOAT && p->kind == TY_DOUBLE) return 1;
        return 2;
    }
    return -1;
}

static int arg_rank(Node *a, Type *p) {
    add_type(a);
    if (p->kind != TY_REF) return value_rank(a, p);
    Type *b = p->base;
    bool lv = is_lvalue(a);
    Class *bc = class_of(b), *ac = class_of(a->ty);
    bool rvalue_ok = b->is_const || p->is_rvref;
    if (p->is_rvref && lv && !a->is_xvalue) return -1;
    if (bc) {
        if (ac && derives_from(ac, bc)) {
            if (!lv && !rvalue_ok) return -1;
            if (a->ty->is_const && !b->is_const) return -1;
            int r = ac == bc ? 0 : 2;
            if (b->is_const && !a->ty->is_const && r == 0) r = 0;
            return r + (p->is_rvref ? 0 : (!lv ? 1 : 0));
        }
        if (!rvalue_ok) return -1;
        if (conv_depth == 0 && has_converting_ctor(bc, a)) return 3;
        return -1;
    }
    if (same_type(unqual(a->ty), unqual(b)) && lv) {
        if (a->ty->is_const && !b->is_const) return -1;
        return 0;
    }
    if (!rvalue_ok) return -1;
    int r = value_rank(a, unqual(b));
    return r;
}

static void fl_add_ctor_templates(void *l, Class *cls, Node *args, Token *tok);
typedef struct {
    Obj **v;
    int n, cap;
} FnList0;

static bool has_converting_ctor(Class *cls, Node *a) {
    if (!cls->complete) return false;
    FnList0 l = {0};
    for (Obj *f = find_method(cls, cls->name); f; f = f->overload) {
        if (l.n == l.cap) l.v = realloc(l.v, sizeof(Obj *) * (l.cap = l.cap ? l.cap * 2 : 8));
        l.v[l.n++] = f;
    }
    conv_depth++;
    Node a1 = *a;
    a1.next = NULL;
    fl_add_ctor_templates(&l, cls, &a1, a->tok);
    bool ok = false;
    for (int i = 0; i < l.n && !ok; i++) {
        Obj *f = l.v[i];
        if (!f->is_ctor || f->is_explicit || f->is_deleted) continue;
        Type *p = own_params(f);
        if (!p) continue;
        if (p->next && !(f->default_args && f->default_args[1])) continue;
        if (class_of(p) == cls) continue; // copy constructors don't convert
        if (arg_rank(a, p) >= 0) ok = true;
    }
    conv_depth--;
    return ok;
}

typedef struct {
    Obj *fn;
    int score;
} Cand;

// Score a candidate for these arguments (lower is better), or -1.
static int score_fn(Obj *fn, Node *args, Node *this_obj) {
    if (fn->is_deleted && 0) return -1;
    Type *p = own_params(fn);
    int np = 0;
    for (Type *q = p; q; q = q->next) np++;
    int na = count_args(args);
    if (na > np && !fn->ty->is_variadic) return -1;
    if (na < np) {
        for (int i = na; i < np; i++)
            if (!fn->default_args || !fn->default_args[i]) return -1;
    }
    int score = 0;
    Node *a = args;
    for (; a && p; a = a->next, p = p->next) {
        int r = arg_rank(a, p);
        if (r < 0) return -1;
        score += r * 16 + (r == 0 && p->kind == TY_REF && p->base->is_const && !a->ty->is_const ? 1 : 0);
    }
    for (; a; a = a->next) score += 5 * 16;
    if (this_obj && fn->is_method) {
        add_type(this_obj);
        Type *ot = this_obj->ty->kind == TY_PTR ? this_obj->ty->base : this_obj->ty;
        if (ot->is_const && !fn->is_const_method) return -1;
        if (!ot->is_const && fn->is_const_method) score += 1;
    }
    if (na < np) score += 2;
    return score;
}

static Obj *pick(Obj **fns, int n, Node *args, Node *this_obj, Token *tok, bool quiet) {
    Obj *best = NULL;
    int best_score = 0;
    bool ambiguous = false;
    for (int i = 0; i < n; i++) {
        int s = score_fn(fns[i], args, this_obj);
        if (s < 0) continue;
        if (!best || s < best_score) {
            best = fns[i];
            best_score = s;
            ambiguous = false;
        } else if (s == best_score && best != fns[i]) {
            // prefer a non-template
            if (best->tmpl == NULL && fns[i]->tmpl == NULL && !fns[i]->is_inline == !best->is_inline) ambiguous = true;
        }
    }
    (void)ambiguous;
    if (!best && !quiet) {
        Str s = {0};
        for (Node *a = args; a; a = a->next) {
            add_type(a);
            str_printf(&s, "%s%s", a == args ? "" : ", ", type_str(a->ty));
        }
        error_tok(tok, "no matching function for call to '%s(%s)'", n ? fns[0]->name : "?", s.buf ? s.buf : "");
    }
    return best;
}

typedef struct {
    Obj **v;
    int n, cap;
} FnList;

static void fl_add(FnList *l, Obj *f) {
    for (int i = 0; i < l->n; i++)
        if (l->v[i] == f) return;
    if (l->n == l->cap) l->v = realloc(l->v, sizeof(Obj *) * (l->cap = l->cap ? l->cap * 2 : 16));
    l->v[l->n++] = f;
}

static void fl_add_set(FnList *l, Obj *set) {
    for (Obj *f = set; f; f = f->overload)
        if (f->is_function) fl_add(l, f);
}

static void fl_add_templates(FnList *l, Template *t, Node *args, Type **targs, int ntargs, Token *tok) {
    for (; t; t = t->next_overload) {
        if (t->is_class) continue;
        Obj *f = deduce_and_instantiate(t, args, targs, ntargs, tok);
        if (f) fl_add(l, f);
    }
}

// Constructor templates: `template <class U> X(const X<U> &)`.
static void fl_add_ctor_templates(void *lp, Class *cls, Node *args, Token *tok) {
    FnList *l = lp;
    char *n = cls->tmpl ? cls->tmpl->name : cls->name;
    VarScope *vs = hashmap_get(&cls->scope->vars, n);
    if (vs && vs->tmpl && !vs->tmpl->is_class) fl_add_templates(l, vs->tmpl, args, NULL, 0, tok);
}

Obj *resolve_overload(Obj *set, Node *args, bool has_this, Token *tok, bool quiet) {
    FnList l = {0};
    fl_add_set(&l, set);
    (void)has_this;
    return pick(l.v, l.n, args, NULL, tok, quiet);
}

// --- calls ---

static Node *default_arg(Obj *fn, int i, Token *tok) {
    Node *d = fn->default_args[i];
    Token *rest;
    Scope *saved = scope;
    if (fn->body_scope && scope == file_scope) scope = fn->body_scope;
    Node *e = assign(&rest, d->tok);
    scope = saved;
    (void)tok;
    return e;
}

// An argument passed to a parameter of type p.
static Node *prepare_arg(Node *a, Type *p, Token *tok) {
    add_type(a);
    if (!p) {
        // through `...`
        if (class_of(a->ty)) return a;
        return pass_arg(a, NULL);
    }
    if (p->kind == TY_REF) return new_cast(bind_ref(p, a, tok), p);
    Class *pc = class_of(p);
    if (pc && cxx_indirect_param(p)) {
        // passed by address: a copy the caller destroys after the call
        Class *ac = class_of(a->ty);
        if (ac == pc && owned_temp(a)) return new_cast(addr_of(a, tok), pointer_to(unqual(p)));
        Obj *v = new_anon_lvar(unqual(p));
        a->next = NULL;
        Node *init = construct(new_unary(ND_ADDR, new_var_node(v, tok), tok), unqual(p), a, tok);
        temps_register(v);
        return new_cast(comma(init, new_unary(ND_ADDR, new_var_node(v, tok), tok), tok), pointer_to(unqual(p)));
    }
    if (pc) {
        Class *ac = class_of(a->ty);
        if (ac == pc && take_temp(a)) return a;
        if (ac && derives_from(ac, pc)) {
            Obj *v = new_anon_lvar(unqual(p));
            Node *init = construct(new_unary(ND_ADDR, new_var_node(v, tok), tok), unqual(p), a, tok);
            return comma(init, new_var_node(v, tok), tok);
        }
        Node *t = convert_to(a, unqual(p), tok);
        take_temp(t);
        return t;
    }
    return pass_arg(convert_to(a, p, tok), p);
}

static Node *finish_call(Node *call) {
    add_type(call);
    if (call->ret_buffer) temps_register(call->ret_buffer);
    return deref_ref(call);
}

static Node *build_args(Type *params, Obj *fn, Node *args, Token *tok, int skip_defaults_from) {
    Node head = {0}, *cur = &head;
    Type *p = params;
    int i = 0;
    Node *a = args;
    while (a) {
        Node *next = a->next;
        a->next = NULL;
        cur = cur->next = prepare_arg(a, p, tok);
        cur->next = NULL;
        if (p) p = p->next;
        a = next;
        i++;
    }
    for (; p; p = p->next, i++) {
        if (!fn || !fn->default_args || !fn->default_args[i]) error_tok(tok, "too few arguments");
        cur = cur->next = prepare_arg(default_arg(fn, i, tok), p, tok);
        cur->next = NULL;
    }
    (void)skip_defaults_from;
    return head.next;
}

Node *call_function(Obj *fn, Node *this_addr, Node *args, Token *tok) {
    return call_overload(fn, this_addr, args, tok, false);
}

// Call fn (already chosen). virtual_ok: dispatch through the vtable.
Node *call_overload(Obj *fn, Node *this_addr, Node *args, Token *tok, bool virtual_ok) {
    if (fn->is_deleted) error_tok(tok, "use of deleted function '%s'", fn->name);
    Node *pre = NULL;
    Node *fnode;
    Node *thisarg = NULL;
    if (fn->is_method) {
        if (!this_addr) this_addr = new_this_node(tok);
        add_type(this_addr);
        Class *oc = class_of(this_addr->ty->base);
        if (oc && oc != fn->cls) this_addr = ptr_to_base(this_addr, oc, fn->cls, tok);
        if (fn->is_virtual && virtual_ok) {
            if (!simple_addr(this_addr)) {
                Obj *v = stash(new_cast(this_addr, pointer_to(fn->cls->ty)), &pre, tok);
                this_addr = new_var_node(v, tok);
            }
            Type *slot = pointer_to(pointer_to(fn->ty));
            Node *vptr = new_unary(ND_DEREF, new_cast(this_addr, pointer_to(slot)), tok);
            Node *entry = new_unary(ND_DEREF, new_add(vptr, new_long(fn->vindex, tok), tok), tok);
            fnode = entry;
        } else {
            mark_referenced(fn);
            fnode = new_var_node(fn, tok);
        }
        thisarg = new_cast(this_addr, fn->ty->params);
    } else {
        mark_referenced(fn);
        fnode = new_var_node(fn, tok);
    }
    Node *a = build_args(own_params(fn), fn, args, tok, 0);
    if (thisarg) {
        thisarg->next = a;
        a = thisarg;
    }
    Node *call = make_call(fnode, a, tok);
    call->func_ty = fn->ty;
    call->ty = fn->ty->return_ty;
    if (pre) {
        Node *r = finish_call(call);
        Node *c = new_binary(ND_COMMA, pre, r, tok);
        add_type(c);
        return c;
    }
    return finish_call(call);
}

// A call through a function pointer or a plain function type.
static Node *call_pointer(Node *fn, Node *args, Token *tok) {
    add_type(fn);
    Type *fty = fn->ty->kind == TY_FUNC ? fn->ty : fn->ty->base;
    Node *a = build_args(fty->params, NULL, args, tok, 0);
    Node *call = make_call(fn, a, tok);
    return finish_call(call);
}

// --- construction and destruction ---

static Node *for_each_element(Node *addr, Type *aty, bool reverse, Node *(*fn)(Node *, Type *, Token *), Token *tok) {
    // for (p = first; p != end; p++) fn(p)
    Type *ety = aty;
    int count = 1;
    while (ety->kind == TY_ARRAY) {
        count *= ety->array_len;
        ety = ety->base;
    }
    Node *probe = fn(new_cast(new_num(0, tok), pointer_to(ety)), ety, tok);
    if (!probe) return NULL;
    Node *pre;
    Obj *base = stash(new_cast(addr, pointer_to(ety)), &pre, tok);
    Obj *i = new_anon_lvar(ty_long);
    Node *loop = new_node(ND_FOR, tok);
    loop->brk_label = new_unique_name();
    loop->cont_label = new_unique_name();
    Node *iv = new_var_node(i, tok);
    if (!reverse) {
        loop->init = expr_stmt_of(new_binary(ND_ASSIGN, iv, new_long(0, tok), tok));
        loop->cond = new_binary(ND_LT, new_var_node(i, tok), new_long(count, tok), tok);
        loop->inc = new_binary(ND_ASSIGN, new_var_node(i, tok), new_binary(ND_ADD, new_var_node(i, tok), new_long(1, tok), tok), tok);
    } else {
        loop->init = expr_stmt_of(new_binary(ND_ASSIGN, iv, new_long(count - 1, tok), tok));
        loop->cond = new_binary(ND_LE, new_long(0, tok), new_var_node(i, tok), tok);
        loop->inc = new_binary(ND_ASSIGN, new_var_node(i, tok), new_binary(ND_SUB, new_var_node(i, tok), new_long(1, tok), tok), tok);
    }
    Node *elem = new_add(new_var_node(base, tok), new_var_node(i, tok), tok);
    loop->then = expr_stmt_of(fn(elem, ety, tok));
    Node *st = new_node(ND_STMT_EXPR, tok);
    st->body = expr_stmt_of(pre);
    st->body->next = loop;
    Node *v = expr_stmt_of(new_num(0, tok));
    loop->next = v;
    add_type(st);
    return st;
}

static Node *default_construct(Node *addr, Type *ty, Token *tok) { return construct(addr, ty, NULL, tok); }

static Node *aggregate_init(Node *addr, Type *ty, Node *args, Token *tok) {
    // memberwise, in order
    Node *pre;
    Obj *p = stash(new_cast(addr, pointer_to(ty)), &pre, tok);
    Node *code = pre;
    Node *a = args;
    for (Member *m = ty->members; m && a; m = m->next) {
        if (m->name && tok_is(m->name, "__vptr")) continue;
        Node *next = a->next;
        a->next = NULL;
        Node *dst = new_unary(ND_MEMBER, new_unary(ND_DEREF, new_var_node(p, tok), tok), tok);
        dst->member = m;
        code = comma(code, construct(new_unary(ND_ADDR, dst, tok), m->ty, a, tok), tok);
        a = next;
    }
    return code;
}

static bool prefer_move;

Node *construct(Node *addr, Type *ty, Node *args, Token *tok) {
    ty = unqual(ty);
    if (ty->kind == TY_ARRAY) {
        if (args) error_tok(tok, "cannot initialize an array like this");
        return for_each_element(addr, ty, false, default_construct, tok);
    }
    Class *cls = class_of(ty);
    if (!cls) {
        if (!args) {
            if (addr->kind == ND_CAST && addr->lhs->kind == ND_NUM) return NULL; // probe
            return new_binary(ND_ASSIGN, new_unary(ND_DEREF, addr, tok), new_cast(new_num(0, tok), ty), tok);
        }
        if (ty->kind == TY_STRUCT || ty->kind == TY_UNION)
            return new_binary(ND_ASSIGN, new_unary(ND_DEREF, addr, tok), args, tok);
        return new_binary(ND_ASSIGN, new_unary(ND_DEREF, addr, tok), convert_to(args, ty, tok), tok);
    }
    if (!cls->complete) error_tok(tok, "'%s' has incomplete type", cls->name);
    int n = count_args(args);
    if (n == 0) {
        Obj *ctor = class_default_ctor(cls);
        if (!ctor) {
            if (cls->has_user_ctor) error_tok(tok, "no default constructor for '%s'", cls->name);
            return NULL;
        }
        if (addr->kind == ND_CAST && addr->lhs->kind == ND_NUM && addr->lhs->val == 0 && !addr->lhs->tok) return addr;
        return call_function(ctor, addr, NULL, tok);
    }
    if (n == 1) {
        add_type(args);
        Class *ac = class_of(args->ty);
        if (ac && derives_from(ac, cls)) {
            Node *src = args;
            if (ac != cls) src = new_unary(ND_DEREF, ptr_to_base(addr_of(args, tok), ac, cls, tok), tok);
            if (ac == cls && take_temp(args))
                return new_binary(ND_ASSIGN, new_unary(ND_DEREF, new_cast(addr, pointer_to(cls->ty)), tok), args, tok);
            // moving: a constructor taking T&&
            if (ac == cls && (args->is_xvalue || prefer_move)) {
                for (Obj *f = find_method(cls, cls->name); f; f = f->overload) {
                    Type *p = own_params(f);
                    if (f->is_ctor && f->cls == cls && p && !p->next && p->kind == TY_REF && p->is_rvref && class_of(p) == cls &&
                        !f->is_deleted) {
                        src->next = NULL;
                        return call_function(f, addr, src, tok);
                    }
                }
            }
            Obj *cc = class_copy_ctor(cls);
            if (!cc) return new_binary(ND_ASSIGN, new_unary(ND_DEREF, new_cast(addr, pointer_to(cls->ty)), tok), src, tok);
            src->next = NULL;
            return call_function(cc, addr, src, tok);
        }
    }
    FnList l = {0};
    Obj *set = find_method(cls, cls->name);
    for (Obj *f = set; f; f = f->overload)
        if (f->is_ctor && f->cls == cls) fl_add(&l, f);
    fl_add_ctor_templates(&l, cls, args, tok);
    Obj *ctor = pick(l.v, l.n, args, NULL, tok, true);
    if (ctor) return call_function(ctor, addr, args, tok);
    if (!cls->has_user_ctor) return aggregate_init(addr, ty, args, tok);
    pick(l.v, l.n, args, NULL, tok, false);
    return NULL;
}

static Node *destroy1(Node *addr, Type *ty, Token *tok) {
    Class *cls = class_of(ty);
    if (!cls) return NULL;
    Obj *d = class_dtor(cls);
    if (!d) return NULL;
    if (addr->kind == ND_CAST && addr->lhs->kind == ND_NUM) return addr; // probe
    return call_function(d, addr, NULL, tok);
}

Node *destroy(Node *addr, Type *ty, Token *tok) {
    ty = unqual(ty);
    if (ty->kind == TY_ARRAY) return for_each_element(addr, ty, true, destroy1, tok);
    return destroy1(addr, ty, tok);
}

// A temporary object of a class type, constructed from args; destroyed at the end of the full-expression.
static Node *make_temp_object(Type *ty, Node *args, Token *tok) {
    ty = unqual(ty);
    Obj *v = new_anon_lvar(ty);
    Node *init = construct(new_unary(ND_ADDR, new_var_node(v, tok), tok), ty, args, tok);
    temps_register(v);
    Node *n = comma(init, new_var_node(v, tok), tok);
    add_type(n);
    return n;
}

// --- operators ---

static void add_namespace_candidates(FnList *l, Scope *sc, const char *name) {
    Token *t = synth_ident(name, NULL);
    for (; sc; sc = sc->parent) {
        if (sc->kind == SC_CLASS) continue;
        VarScope *vs = lookup_in(sc, t);
        if (vs && vs->var) fl_add_set(l, vs->var);
        if (sc->kind == SC_NAMESPACE) {
            // keep looking outward: overloads in enclosing namespaces are visible too
        }
    }
}

static Template *find_fn_templates(Scope *sc, const char *name) {
    Token *t = synth_ident(name, NULL);
    for (; sc; sc = sc->parent) {
        VarScope *vs = lookup_in(sc, t);
        if (vs && vs->tmpl && !vs->tmpl->is_class) return vs->tmpl;
    }
    return NULL;
}

static Scope *class_namespace(Class *c) {
    Scope *s = c->scope;
    while (s && s->kind != SC_NAMESPACE) s = s->parent;
    return s;
}

// Candidates for `a op b`: members of a's class, and functions found from here and in the operands' namespaces.
static Obj *find_operator(const char *op, Node *lhs, Node *rhs, bool *is_member, Token *tok) {
    char *name = format("operator%s", op);
    FnList members = {0}, frees = {0};
    Class *lc = class_of(lhs->ty);
    if (lc) {
        Obj *set = find_method(lc, name);
        fl_add_set(&members, set);
    }
    add_namespace_candidates(&frees, scope, name);
    Class *cs[2] = {lc, rhs ? class_of(rhs->ty) : NULL};
    for (int i = 0; i < 2; i++)
        if (cs[i]) {
            add_namespace_candidates(&frees, class_namespace(cs[i]), name);
            // friends declared in the class live in its namespace
            if (cs[i]->tmpl) add_namespace_candidates(&frees, cs[i]->tmpl->scope, name);
        }
    Node *args = NULL;
    Node a1 = *lhs;
    a1.next = NULL;
    if (rhs) {
        Node a2 = *rhs;
        a2.next = NULL;
        a1.next = &a2;
        Template *t = find_fn_templates(scope, name);
        for (int i = 0; i < 2; i++)
            if (cs[i]) {
                Template *t2 = find_fn_templates(class_namespace(cs[i]), name);
                if (t2 && t2 != t) fl_add_templates(&frees, t2, &a1, NULL, 0, tok);
            }
        fl_add_templates(&frees, t, &a1, NULL, 0, tok);
        args = &a1;
        Obj *m = pick(members.v, members.n, &a2, lhs, tok, true);
        Obj *f = pick(frees.v, frees.n, args, NULL, tok, true);
        if (m && f) {
            int sm = score_fn(m, &a2, lhs), sf = score_fn(f, args, NULL);
            *is_member = sm <= sf;
            return sm <= sf ? m : f;
        }
        *is_member = m != NULL;
        return m ? m : f;
    }
    Template *t = find_fn_templates(scope, name);
    fl_add_templates(&frees, t, &a1, NULL, 0, tok);
    Obj *m = pick(members.v, members.n, NULL, lhs, tok, true);
    Obj *f = pick(frees.v, frees.n, &a1, NULL, tok, true);
    *is_member = m != NULL;
    return m ? m : f;
}

static Node *apply_operator(Obj *fn, bool member, Node *lhs, Node *rhs, Token *tok) {
    lhs->next = NULL;
    if (rhs) rhs->next = NULL;
    if (member) return call_overload(fn, addr_of(lhs, tok), rhs, tok, true);
    lhs->next = rhs;
    return call_function(fn, NULL, lhs, tok);
}

static bool wants_overload(Node *n) {
    add_type(n);
    Class *c = class_of(n->ty);
    return c != NULL;
}

static bool enum_has_operator(Node *n, const char *op) {
    add_type(n);
    if (n->ty->kind != TY_ENUM || !n->ty->enum_name) return false;
    Token *t = synth_ident(format("operator%s", op), NULL);
    for (Scope *sc = scope; sc; sc = sc->parent) {
        VarScope *vs = lookup_in(sc, t);
        if (vs && vs->var) return true;
    }
    return false;
}

Node *cxx_binary(const char *op, Node *lhs, Node *rhs, Token *tok) {
    add_type(lhs);
    add_type(rhs);
    if (!wants_overload(lhs) && !wants_overload(rhs) && !enum_has_operator(lhs, op) && !enum_has_operator(rhs, op))
        return NULL;
    bool member;
    Obj *fn = find_operator(op, lhs, rhs, &member, tok);
    if (fn) return apply_operator(fn, member, lhs, rhs, tok);
    // the rewritten forms
    if (!strcmp(op, "!=")) {
        fn = find_operator("==", lhs, rhs, &member, tok);
        if (fn) return new_unary(ND_NOT, to_bool(apply_operator(fn, member, lhs, rhs, tok)), tok);
    }
    if (!strcmp(op, ">")) {
        fn = find_operator("<", rhs, lhs, &member, tok);
        if (fn) return apply_operator(fn, member, rhs, lhs, tok);
    }
    if (!strcmp(op, "<=")) {
        fn = find_operator("<", rhs, lhs, &member, tok);
        if (fn) return new_unary(ND_NOT, to_bool(apply_operator(fn, member, rhs, lhs, tok)), tok);
    }
    if (!strcmp(op, ">=")) {
        fn = find_operator("<", lhs, rhs, &member, tok);
        if (fn) return new_unary(ND_NOT, to_bool(apply_operator(fn, member, lhs, rhs, tok)), tok);
    }
    if (!strcmp(op, "&&") || !strcmp(op, "||")) return NULL;
    if (!strcmp(op, "==") || !strcmp(op, "!=") || !strcmp(op, "<") || !strcmp(op, ">") || !strcmp(op, "<=") ||
        !strcmp(op, ">=")) {
        // a class converting to a scalar
        Class *lc = class_of(lhs->ty), *rc = class_of(rhs->ty);
        if ((!lc || conversion_op(lc, NULL)) && (!rc || conversion_op(rc, NULL))) return NULL;
    }
    if (class_of(lhs->ty) && conversion_op(class_of(lhs->ty), NULL) && !class_of(rhs->ty)) return NULL;
    error_tok(tok, "no operator%s for '%s' and '%s'", op, type_str(lhs->ty), type_str(rhs->ty));
}

// Convert class operands that have conversion functions, for the built-in operators.
Node *cxx_scalar(Node *n) {
    add_type(n);
    Class *c = class_of(n->ty);
    if (!c) return n;
    Obj *op = conversion_op(c, NULL);
    if (!op) return n;
    return deref_ref(call_method(op, n, NULL, n->tok));
}

Node *cxx_unary(const char *op, Node *e, Token *tok) {
    add_type(e);
    if (!wants_overload(e)) return NULL;
    bool member;
    Obj *fn;
    if (!strcmp(op, "++post") || !strcmp(op, "--post")) {
        char o[3] = {op[0], op[1], 0};
        Node *dummy = new_num(0, tok);
        add_type(dummy);
        fn = find_operator(o, e, dummy, &member, tok);
        if (!fn) error_tok(tok, "no postfix operator%s", o);
        return apply_operator(fn, member, e, dummy, tok);
    }
    fn = find_operator(op, e, NULL, &member, tok);
    if (!fn) {
        if (!strcmp(op, "!")) return new_unary(ND_NOT, to_bool(e), tok);
        if (!strcmp(op, "&")) return NULL;
        error_tok(tok, "no operator%s for '%s'", op, type_str(e->ty));
    }
    return apply_operator(fn, member, e, NULL, tok);
}

Node *cxx_assign(Node *lhs, Node *rhs, Token *tok) {
    add_type(lhs);
    add_type(rhs);
    Class *lc = class_of(lhs->ty);
    if (!lc) {
        if (lhs->ty->kind == TY_STRUCT || lhs->ty->kind == TY_UNION) return new_binary(ND_ASSIGN, lhs, rhs, tok);
        if (lhs->ty->kind == TY_ARRAY) {
            // memberwise array copy in synthesized assignment operators
            Node *n = new_binary(ND_ASSIGN, lhs, rhs, tok);
            return n;
        }
        return new_binary(ND_ASSIGN, lhs, convert_to(rhs, lhs->ty, tok), tok);
    }
    // a user operator=, or the implicit one
    FnList l = {0};
    Obj *set = find_method(lc, "operator=");
    for (Obj *f = set; f; f = f->overload)
        if (f->cls == lc) fl_add(&l, f);
    Obj *fn = pick(l.v, l.n, rhs, lhs, tok, true);
    if (fn) {
        // the implicit copy assignment takes the bytes of a temporary
        Class *rc = class_of(rhs->ty);
        if (rc == lc && owned_temp(rhs) && fn->is_defaulted == false && fn->body && !fn->tok && 0) return NULL;
        lhs->next = NULL;
        rhs->next = NULL;
        return call_overload(fn, addr_of(lhs, tok), rhs, tok, false);
    }
    Obj *ca = class_copy_assign(lc);
    Class *rc = class_of(rhs->ty);
    if (rc != lc) {
        if (rc && derives_from(rc, lc)) rhs = new_unary(ND_DEREF, ptr_to_base(addr_of(rhs, tok), rc, lc, tok), tok);
        else rhs = convert_to(rhs, lc->ty, tok);
    }
    if (!ca) return new_binary(ND_ASSIGN, lhs, rhs, tok);
    lhs->next = NULL;
    rhs->next = NULL;
    return call_overload(ca, addr_of(lhs, tok), rhs, tok, false);
}

// --- primary expressions ---

static int read_targs(Token **rest, Token *tok, Type ***out) {
    // `<` types `>`; values are not supported for explicit function template arguments
    Type **targs = xcalloc(16, sizeof(Type *));
    int n = 0;
    tok = skip(tok, "<");
    while (!equal(tok, ">") && !equal(tok, ">>")) {
        if (n) tok = skip(tok, ",");
        if (is_typename(tok)) targs[n++] = typename(&tok, tok);
        else {
            Token *r;
            int64_t v = const_expr(&r, tok);
            (void)v;
            targs[n++] = NULL;
            tok = r;
        }
    }
    if (equal(tok, ">>")) {
        Token *second = copy_tok(tok);
        second->loc++;
        second->len = 1;
        second->next = tok->next;
        tok->len = 1;
        tok->next = second;
    }
    *rest = skip(tok, ">");
    *out = targs;
    return n;
}

static Node *overload_node(VarScope *vs, Node *this_addr, Token *tok) {
    Node *n = new_node(ND_OVERLOAD, tok);
    n->ovl = vs->var;
    n->ovl_tmpl = vs->tmpl;
    n->this_addr = this_addr;
    n->ty = ty_void;
    return n;
}

static Node *parse_args(Token **rest, Token *tok) {
    Node head = {0}, *cur = &head;
    tok = skip(tok, "(");
    while (!equal(tok, ")")) {
        if (cur != &head) tok = skip(tok, ",");
        cur = cur->next = assign(&tok, tok);
        add_type(cur);
    }
    *rest = tok->next;
    return head.next;
}

static Node *parse_brace_args(Token **rest, Token *tok) {
    Node head = {0}, *cur = &head;
    tok = skip(tok, "{");
    while (!equal(tok, "}")) {
        if (cur != &head) {
            tok = skip(tok, ",");
            if (equal(tok, "}")) break;
        }
        cur = cur->next = assign(&tok, tok);
        add_type(cur);
    }
    *rest = tok->next;
    return head.next;
}

// Call an overload set with arguments.
static Node *call_set(Node *ov, Node *args, Token *tok) {
    FnList l = {0};
    for (Obj *f = ov->ovl; f; f = f->overload)
        if (f->is_function) fl_add(&l, f);
    fl_add_templates(&l, ov->ovl_tmpl, args, ov->ovl_targs, ov->ovl_ntargs, tok);
    Node *this_obj = NULL;
    if (ov->this_addr) {
        add_type(ov->this_addr);
        this_obj = new_unary(ND_DEREF, ov->this_addr, tok);
        add_type(this_obj);
    }
    Obj *fn = pick(l.v, l.n, args, this_obj, tok, false);
    if (fn->is_method && !ov->this_addr) {
        if (!this_var()) error_tok(tok, "cannot call member function '%s' without an object", fn->name);
    }
    return call_overload(fn, fn->is_method ? ov->this_addr : NULL, args, tok, !ov->nonvirtual);
}

// A data member found by unqualified lookup inside a member function.
static Member *find_data_member(Class *cls, Token *tok) {
    if (!cls->complete && !cls->ty->members) return NULL;
    return get_struct_member(cls->ty, tok);
}

static Node *lambda(Token **rest, Token *tok);
static Node *new_expr(Token **rest, Token *tok);
static Node *delete_expr(Token **rest, Token *tok);
static Node *cast_expr(Token **rest, Token *tok);

// A use of a type name as a function: T(args), T{args}, T().
static Node *functional_cast(Token **rest, Token *tok, Type *ty) {
    Node *args;
    bool brace = equal(tok, "{");
    if (brace) args = parse_brace_args(rest, tok);
    else args = parse_args(rest, tok);
    if (class_of(ty)) return make_temp_object(ty, args, tok);
    if (!args) return new_cast(new_num(0, tok), ty);
    return convert_to(args, ty, tok);
}

Node *cxx_primary(Token **rest, Token *tok) {
    Token *start = tok;
    if (equal(tok, "this")) {
        *rest = tok->next;
        return new_this_node(tok);
    }
    if (equal(tok, "nullptr")) {
        *rest = tok->next;
        return new_typed_num(0, ty_nullptr, tok);
    }
    if (equal(tok, "new") || (equal(tok, "::") && equal(tok->next, "new"))) return new_expr(rest, equal(tok, "::") ? tok->next : tok);
    if (equal(tok, "delete") || (equal(tok, "::") && equal(tok->next, "delete")))
        return delete_expr(rest, equal(tok, "::") ? tok->next : tok);
    if (equal(tok, "static_cast") || equal(tok, "reinterpret_cast") || equal(tok, "const_cast") || equal(tok, "dynamic_cast"))
        return cast_expr(rest, tok);
    if (equal(tok, "throw")) return cxx_throw(rest, tok);
    if (equal(tok, "[")) return lambda(rest, tok);
    if (equal(tok, "noexcept") && equal(tok->next, "(")) {
        Node *e = parse_args(rest, tok->next);
        (void)e;
        return new_typed_num(1, ty_bool, tok);
    }
    if (equal(tok, "sizeof") && equal(tok->next, "...")) {
        Token *t = skip(tok->next->next, "(");
        *rest = skip(t->next, ")");
        return new_ulong(0, tok);
    }
    if (equal(tok, "typeid")) error_tok(tok, "typeid is not supported");
    if (equal(tok, "alignof") && equal(tok->next, "(")) {
        Type *ty = typename(&tok, tok->next->next);
        *rest = skip(tok, ")");
        return new_ulong(ty->align, start);
    }

    // types used as functions: `int(x)`, `T(args)`, `std::string("x")`
    if (is_typename(tok) && !equal(tok, "auto")) {
        Token *t = tok;
        Type *ty = NULL;
        if (cxx_is_type_start(tok) && !equal(tok, "decltype")) ty = cxx_type_name(&t, tok);
        if (!ty && !(tok->kind == TK_IDENT && (equal(tok->next, "::") || equal(tok->next, "<")))) {
            Token *t2;
            ty = declspec(&t2, tok, NULL);
            t = t2;
        }
        if (ty && (equal(t, "(") || equal(t, "{"))) return functional_cast(rest, t, ty);
        if (ty && !equal(t, "::") && !(tok->kind == TK_IDENT && (equal(tok->next, "::") || equal(tok->next, "<"))))
            error_tok(tok, "expected an expression");
    }

    if (tok->kind != TK_IDENT && !equal(tok, "::") && !equal(tok, "operator") && !equal(tok, "~")) return NULL;

    Token *t = tok;
    Scope *qual = cxx_qualifier(&t, tok);
    Token *name = t;
    if (equal(t, "operator")) {
        name = cxx_operator_name(&t, t);
    } else if (equal(t, "~") && qual) {
        name = synth_ident(format("~%.*s", t->next->len, t->next->loc), t->next);
        t = t->next->next;
    } else if (t->kind == TK_IDENT) {
        t = t->next;
    } else {
        return NULL;
    }

    VarScope *vs = NULL;
    Node *this_addr = NULL;
    if (qual) {
        vs = lookup_in(qual, name);
        if (!vs) {
            if (qual->kind == SC_CLASS && qual->cls) {
                Member *m = find_data_member(qual->cls, name);
                if (m && this_var()) {
                    *rest = t;
                    Node *obj = new_unary(ND_DEREF, new_this_node(tok), tok);
                    return deref_ref(struct_ref(obj, name));
                }
                // a constructor name used as a type: `A::A`
            }
            error_tok(name, "'%.*s' is not a member of '%s'", name->len, name->loc, qual->name ? qual->name : "");
        }
        if (vs->var && vs->var->is_function && vs->var->is_method && this_var()) {
            Node *n = overload_node(vs, NULL, name);
            n->this_addr = new_this_node(tok);
            n->nonvirtual = true;
            if (equal(t, "<") && vs->tmpl) n->ovl_ntargs = read_targs(&t, t, &n->ovl_targs);
            *rest = t;
            return n;
        }
    } else {
        // unqualified: scopes from the inside out; class scopes see their data members
        for (Scope *sc = scope; sc; sc = sc->parent) {
            if (sc->kind == SC_CLASS && sc->cls) {
                Member *m = name->kind == TK_IDENT ? find_data_member(sc->cls, name) : NULL;
                if (m && this_var()) {
                    *rest = t;
                    Node *obj = new_unary(ND_DEREF, new_this_node(tok), tok);
                    return deref_ref(struct_ref(obj, name));
                }
            }
            vs = lookup_in(sc, name);
            if (vs) break;
        }
    }
    if (!vs) return NULL;

    if (vs->var && vs->var->is_function) {
        Node *n = overload_node(vs, NULL, name);
        if (vs->var->is_method && this_var()) n->this_addr = new_this_node(tok);
        if (equal(t, "<") && (vs->tmpl || 1)) {
            Token *e = skip_balanced(t);
            if (equal(e, "(")) n->ovl_ntargs = read_targs(&t, t, &n->ovl_targs);
        }
        *rest = t;
        if (!equal(t, "(")) {
            // used as a value: the only (or first) function
            Obj *f = vs->var;
            if (n->ovl_tmpl && !f) {
                f = instantiate_function(n->ovl_tmpl, n->ovl_targs, xcalloc(16, 8), n->ovl_ntargs, tok);
            }
            if (f->is_method && !f->is_static) return n;
            mark_referenced(f);
            return new_var_node(f, tok);
        }
        return n;
    }
    if (vs->type_def && !vs->var && (equal(t, "(") || equal(t, "{"))) return functional_cast(rest, t, vs->type_def);
    if (!vs->var && vs->tmpl && !vs->tmpl->is_class) {
        Node *n = overload_node(vs, NULL, name);
        if (equal(t, "<")) n->ovl_ntargs = read_targs(&t, t, &n->ovl_targs);
        *rest = t;
        if (!equal(t, "(")) {
            Obj *f = instantiate_function(vs->tmpl, n->ovl_targs, xcalloc(16, 8), n->ovl_ntargs, tok);
            mark_referenced(f);
            return new_var_node(f, tok);
        }
        return n;
    }
    if (vs->var) {
        *rest = t;
        Node *n = new_var_node(vs->var, name);
        return deref_ref(n);
    }
    if (vs->enum_ty) {
        *rest = t;
        if (vs->enum_ty->kind == TY_ENUM) return new_typed_num(vs->enum_val, vs->enum_ty, name);
        return new_typed_num(vs->enum_val, vs->enum_ty, name);
    }
    if (vs->type_def || (vs->tmpl && vs->tmpl->is_class)) {
        Token *t2;
        Type *ty = cxx_type_name(&t2, tok);
        if (ty && (equal(t2, "(") || equal(t2, "{"))) return functional_cast(rest, t2, ty);
    }
    return NULL;
}

// --- postfix ---

static Node *member_access(Node *obj, Token **rest, Token *tok) {
    // tok is the member name (after `.` or `->`)
    add_type(obj);
    Class *cls = class_of(obj->ty);
    if (equal(tok, "template")) tok = tok->next;
    if (equal(tok, "~")) {
        // a pseudo-destructor or explicit destructor call: obj.~T()
        Token *t = tok->next;
        Type *ty = NULL;
        if (t->kind == TK_IDENT) {
            Token *t2 = NULL;
            ty = cxx_type_name(&t2, t);
            t = ty ? t2 : t->next;
        }
        t = skip(skip(t, "("), ")");
        *rest = t;
        Node *d = cls ? destroy(addr_of(obj, tok), obj->ty, tok) : NULL;
        if (cls && cls->polymorphic && class_dtor(cls) && class_dtor(cls)->is_virtual)
            d = call_overload(class_dtor(cls), addr_of(obj, tok), NULL, tok, true);
        return d ? d : new_cast(new_num(0, tok), ty_void);
    }
    if (!cls) {
        *rest = tok->next;
        return deref_ref(struct_ref(obj, tok));
    }
    Token *t = tok;
    Scope *qual = cxx_qualifier(&t, tok);
    Token *name = t;
    if (equal(t, "operator")) name = cxx_operator_name(&t, t);
    else t = t->next;
    if (!qual) {
        Member *m = get_struct_member(cls->ty, name);
        if (m) {
            *rest = t;
            return deref_ref(struct_ref(obj, name));
        }
    }
    VarScope *vs = lookup_in(qual ? qual : cls->scope, name);
    if (!vs) error_tok(name, "'%s' has no member named '%.*s'", cls->name, name->len, name->loc);
    if (vs->var && vs->var->is_function) {
        Node *n = overload_node(vs, addr_of(obj, tok), name);
        n->nonvirtual = qual != NULL;
        if (equal(t, "<")) n->ovl_ntargs = read_targs(&t, t, &n->ovl_targs);
        *rest = t;
        return n;
    }
    if (vs->tmpl && !vs->tmpl->is_class) {
        Node *n = overload_node(vs, addr_of(obj, tok), name);
        if (equal(t, "<")) n->ovl_ntargs = read_targs(&t, t, &n->ovl_targs);
        *rest = t;
        return n;
    }
    *rest = t;
    if (vs->var) return deref_ref(new_var_node(vs->var, name));
    if (vs->enum_ty) return new_typed_num(vs->enum_val, vs->enum_ty, name);
    error_tok(name, "bad member access");
}

Node *cxx_postfix(Token **rest, Token *tok, Node *node, bool *handled) {
    *handled = true;
    add_type(node);
    if (equal(tok, "(")) {
        if (node->kind == ND_OVERLOAD) {
            Node *args = parse_args(rest, tok);
            return call_set(node, args, tok);
        }
        Class *c = class_of(node->ty);
        if (c) {
            Node *args = parse_args(rest, tok);
            Obj *set = find_method(c, "operator()");
            VarScope *vs = lookup_in(c->scope, synth_ident("operator()", NULL));
            if (!set && !(vs && vs->tmpl)) error_tok(tok, "'%s' is not callable", c->name);
            Node ov = {0};
            ov.kind = ND_OVERLOAD;
            ov.ovl = set;
            ov.this_addr = addr_of(node, tok);
            ov.ovl_tmpl = vs ? vs->tmpl : NULL;
            return call_set(&ov, args, tok);
        }
        if (node->ty->kind == TY_FUNC || (node->ty->kind == TY_PTR && node->ty->base->kind == TY_FUNC)) {
            Node *args = parse_args(rest, tok);
            return call_pointer(node, args, tok);
        }
        *handled = false;
        return node;
    }
    if (equal(tok, "[") && class_of(node->ty)) {
        Node *idx = expr(&tok, tok->next);
        *rest = skip(tok, "]");
        bool member;
        Obj *fn = find_operator("[]", node, idx, &member, tok);
        if (!fn) error_tok(tok, "no operator[] for '%s'", type_str(node->ty));
        return apply_operator(fn, member, node, idx, tok);
    }
    if (equal(tok, ".")) return member_access(node, rest, tok->next);
    if (equal(tok, "->")) {
        Node *obj;
        Class *c = class_of(node->ty);
        if (c) {
            // operator-> until a pointer comes back
            Node *p = node;
            for (int i = 0; i < 8 && class_of(p->ty); i++) {
                bool member;
                Obj *fn = find_operator("->", p, NULL, &member, tok);
                if (!fn) error_tok(tok, "no operator-> for '%s'", type_str(p->ty));
                p = apply_operator(fn, member, p, NULL, tok);
                add_type(p);
            }
            obj = new_unary(ND_DEREF, p, tok);
        } else {
            obj = new_unary(ND_DEREF, node, tok);
        }
        add_type(obj);
        return member_access(obj, rest, tok->next);
    }
    if ((equal(tok, "++") || equal(tok, "--")) && class_of(node->ty)) {
        *rest = tok->next;
        return cxx_unary(equal(tok, "++") ? "++post" : "--post", node, tok);
    }
    *handled = false;
    return node;
}

// --- new and delete ---

static Type *new_type_id(Token **rest, Token *tok, Node **count) {
    *count = NULL;
    bool paren = equal(tok, "(");
    if (paren) tok = tok->next;
    VarAttr attr = {0};
    Type *ty = declspec(&tok, tok, &attr);
    while (equal(tok, "*") || equal(tok, "&")) {
        ty = equal(tok, "*") ? pointer_to(ty) : ref_to(ty, false);
        tok = tok->next;
        while (equal(tok, "const")) {
            ty = const_of(ty);
            tok = tok->next;
        }
    }
    if (equal(tok, "[")) {
        *count = expr(&tok, tok->next);
        tok = skip(tok, "]");
        while (equal(tok, "[")) {
            int64_t n = const_expr(&tok, tok->next);
            tok = skip(tok, "]");
            ty = array_of(ty, (int)n);
        }
    }
    if (paren) tok = skip(tok, ")");
    *rest = tok;
    return ty;
}

static Node *new_expr(Token **rest, Token *tok) {
    Token *start = tok;
    tok = tok->next;
    Node *placement = NULL;
    if (equal(tok, "(") && !is_typename(tok->next)) {
        Node *args = parse_args(&tok, tok);
        placement = args;
    }
    Node *count;
    Type *ty = new_type_id(&tok, tok, &count);
    Node *args = NULL;
    bool has_init = false;
    if (equal(tok, "(")) {
        args = parse_args(&tok, tok);
        has_init = true;
    } else if (equal(tok, "{")) {
        args = parse_brace_args(&tok, tok);
        has_init = true;
    }
    *rest = tok;
    Obj *malloc_fn = c_function("malloc", pointer_to(ty_void), ty_ulong, NULL);
    if (count) {
        // new T[n]: the count in the 8 bytes before the array
        Node *pre;
        Obj *n = stash(new_cast(count, ty_long), &pre, start);
        Node *bytes = new_binary(ND_ADD, new_binary(ND_MUL, new_var_node(n, start), new_long(ty->size, start), start),
                                 new_long(8, start), start);
        Node *mem = call_c(malloc_fn, bytes, NULL, start);
        Obj *raw = new_anon_lvar(pointer_to(ty_long));
        Node *code = comma(pre, new_binary(ND_ASSIGN, new_var_node(raw, start), new_cast(mem, pointer_to(ty_long)), start), start);
        code = comma(code, new_binary(ND_ASSIGN, new_unary(ND_DEREF, new_var_node(raw, start), start), new_var_node(n, start), start), start);
        Obj *arr = new_anon_lvar(pointer_to(ty));
        code = comma(code, new_binary(ND_ASSIGN, new_var_node(arr, start),
                                      new_cast(new_add(new_var_node(raw, start), new_num(1, start), start), pointer_to(ty)), start),
                     start);
        Node *ctor = construct(new_cast(new_num(0, NULL), pointer_to(ty)), ty, NULL, start);
        bool zero = has_init && !class_of(ty);
        if ((ctor && class_of(ty)) || zero) {
            // for (i = 0; i < n; i++) construct(&arr[i])
            Obj *i = new_anon_lvar(ty_long);
            Node *loop = new_node(ND_FOR, start);
            loop->brk_label = new_unique_name();
            loop->cont_label = new_unique_name();
            loop->init = expr_stmt_of(new_binary(ND_ASSIGN, new_var_node(i, start), new_long(0, start), start));
            loop->cond = new_binary(ND_LT, new_var_node(i, start), new_var_node(n, start), start);
            loop->inc = new_binary(ND_ASSIGN, new_var_node(i, start), new_binary(ND_ADD, new_var_node(i, start), new_long(1, start), start), start);
            Node *elem = new_add(new_var_node(arr, start), new_var_node(i, start), start);
            Node *c = construct(elem, ty, NULL, start);
            loop->then = expr_stmt_of(c ? c : new_num(0, start));
            Node *st = new_node(ND_STMT_EXPR, start);
            st->body = expr_stmt_of(code);
            st->body->next = loop;
            loop->next = expr_stmt_of(new_var_node(arr, start));
            add_type(st);
            return st;
        }
        Node *r = comma(code, new_var_node(arr, start), start);
        add_type(r);
        return r;
    }
    Node *mem;
    if (placement) mem = placement;
    else mem = call_c(malloc_fn, new_long(ty->size ? ty->size : 1, start), NULL, start);
    Obj *p = new_anon_lvar(pointer_to(ty));
    Node *code = new_binary(ND_ASSIGN, new_var_node(p, start), new_cast(mem, pointer_to(ty)), start);
    Node *init;
    if (class_of(ty)) init = construct(new_var_node(p, start), ty, args, start);
    else if (has_init) init = construct(new_var_node(p, start), ty, args, start);
    else init = NULL;
    code = comma(code, init, start);
    Node *r = comma(code, new_var_node(p, start), start);
    add_type(r);
    return r;
}

static Node *delete_expr(Token **rest, Token *tok) {
    Token *start = tok;
    tok = tok->next;
    bool arr = false;
    if (equal(tok, "[") && equal(tok->next, "]")) {
        arr = true;
        tok = tok->next->next;
    }
    Node *e = cast(rest, tok);
    add_type(e);
    if (e->ty->kind != TY_PTR) error_tok(start, "delete of a non-pointer");
    Type *ty = e->ty->base;
    Obj *free_fn = c_function("free", ty_void, pointer_to(ty_void), NULL);
    Node *pre;
    Obj *p = stash(e, &pre, start);
    Node *body;
    if (arr) {
        // destroy n elements from the last, then free the block with its count
        Node *raw = new_sub(new_cast(new_var_node(p, start), pointer_to(ty_long)), new_num(1, start), start);
        Node *dtor = construct(new_cast(new_num(0, NULL), pointer_to(ty)), ty, NULL, start);
        (void)dtor;
        Node *d = destroy1(new_cast(new_num(0, start), pointer_to(ty)), ty, start);
        Node *code = NULL;
        if (d) {
            Obj *i = new_anon_lvar(ty_long);
            Node *loop = new_node(ND_FOR, start);
            loop->brk_label = new_unique_name();
            loop->cont_label = new_unique_name();
            loop->init = expr_stmt_of(new_binary(ND_ASSIGN, new_var_node(i, start), new_unary(ND_DEREF, raw, start), start));
            loop->cond = new_binary(ND_LT, new_long(0, start), new_var_node(i, start), start);
            loop->inc = new_binary(ND_ASSIGN, new_var_node(i, start), new_binary(ND_SUB, new_var_node(i, start), new_long(1, start), start), start);
            Node *elem = new_add(new_var_node(p, start), new_sub(new_var_node(i, start), new_long(1, start), start), start);
            loop->then = expr_stmt_of(destroy1(elem, ty, start));
            code = loop;
        }
        Node *fr = expr_stmt_of(call_c(free_fn, new_sub(new_cast(new_var_node(p, start), pointer_to(ty_long)), new_num(1, start), start), NULL, start));
        if (code) code->next = fr;
        else code = fr;
        body = code;
    } else {
        Class *c = class_of(ty);
        Node *d = NULL;
        Obj *dt = c ? class_dtor(c) : NULL;
        if (dt) d = call_overload(dt, new_var_node(p, start), NULL, start, true);
        Node *fr = expr_stmt_of(call_c(free_fn, new_var_node(p, start), NULL, start));
        if (d) {
            body = expr_stmt_of(d);
            body->next = fr;
        } else {
            body = fr;
        }
    }
    Node *ifn = new_node(ND_IF, start);
    ifn->cond = new_var_node(p, start);
    ifn->then = block_of(body, start);
    Node *st = new_node(ND_STMT_EXPR, start);
    st->body = expr_stmt_of(pre);
    st->body->next = ifn;
    ifn->next = expr_stmt_of(new_cast(new_num(0, start), ty_void));
    add_type(st);
    return st;
}

static Node *cast_expr(Token **rest, Token *tok) {
    Token *start = tok;
    tok = skip(tok->next, "<");
    Type *ty = typename(&tok, tok);
    if (equal(tok, ">>")) {
        Token *second = copy_tok(tok);
        second->loc++;
        second->len = 1;
        second->next = tok->next;
        tok->len = 1;
        tok->next = second;
    }
    tok = skip(tok, ">");
    tok = skip(tok, "(");
    Node *e = expr(&tok, tok);
    *rest = skip(tok, ")");
    add_type(e);
    if (ty->kind == TY_REF) {
        Class *tc = class_of(ty->base), *ec = class_of(e->ty);
        if (tc && ec && tc != ec && derives_from(tc, ec)) {
            // a downcast: the base subobject is at offset 0 along the primary chain
            return new_unary(ND_DEREF, new_cast(addr_of(e, start), pointer_to(ty->base)), start);
        }
        if (!is_lvalue(e) && !class_of(e->ty)) return convert_to(e, ty->base, start);
        Node *d = new_unary(ND_DEREF, new_cast(addr_of(e, start), pointer_to(ty->base)), start);
        add_type(d);
        d->is_xvalue = ty->is_rvref;
        return d;
    }
    if (ty->kind == TY_PTR && e->ty->kind == TY_PTR) {
        Class *tc = class_of(ty->base), *ec = class_of(e->ty->base);
        if (tc && ec && tc != ec && derives_from(ec, tc)) return ptr_to_base(e, ec, tc, start);
        return new_cast(e, ty);
    }
    if (class_of(ty)) {
        e->next = NULL;
        return make_temp_object(ty, e, start);
    }
    return convert_to(e, ty, start);
}

// --- exceptions (not supported: throw aborts) ---

Node *cxx_throw(Token **rest, Token *tok) {
    Token *start = tok;
    tok = tok->next;
    if (!equal(tok, ";") && !equal(tok, ")") && !equal(tok, ",")) {
        Node *e = assign(&tok, tok);
        add_type(e);
        (void)e;
    }
    *rest = tok;
    char *msg = "terminate called after throwing an exception\n";
    Obj *w = c_function("write", ty_long, ty_int, pointer_to(ty_void));
    Obj *ab = c_function("abort", ty_void, NULL, NULL);
    Obj *s = new_string_literal(msg, array_of(ty_char, (int)strlen(msg) + 1));
    mark_referenced(w);
    Node *args = pass_arg(new_num(2, start), ty_int);
    args->next = pass_arg(new_var_node(s, start), pointer_to(ty_void));
    args->next->next = new_cast(new_long((long)strlen(msg), start), ty_ulong);
    Type *wty = func_type(ty_long);
    wty->params = copy_type(ty_int);
    wty->params->next = pointer_to(ty_void);
    wty->params->next->next = copy_type(ty_ulong);
    Node *callw = make_call(new_cast(new_var_node(w, start), pointer_to(wty)), args, start);
    Node *e = comma(callw, call_c(ab, NULL, NULL, start), start);
    Node *n = new_cast(e, ty_void);
    return n;
}

Node *cxx_try(Token **rest, Token *tok) {
    tok = skip(tok->next, "{");
    Node *body = compound_stmt(&tok, tok);
    while (equal(tok, "catch")) {
        tok = skip(tok->next, "(");
        int depth = 1;
        while (depth) {
            if (equal(tok, "(")) depth++;
            else if (equal(tok, ")")) depth--;
            tok = tok->next;
        }
        tok = skip_balanced(tok);
    }
    *rest = tok;
    return body;
}

// --- declarations of local objects ---

static Type *replace_auto(Type *declty, Type *et) {
    if (declty == ty_auto || (declty->origin == ty_auto) || (declty->kind == TY_VOID && declty->name && 0)) return et;
    if (unqual(declty) == ty_auto || (declty->is_const && declty->origin == ty_auto)) return declty->is_const ? const_of(et) : et;
    if (declty->kind == TY_PTR) {
        Type *b = replace_auto(declty->base, et->kind == TY_PTR ? et->base : et);
        Type *t = pointer_to(b);
        t->name = declty->name;
        return t;
    }
    if (declty->kind == TY_REF) {
        Type *b = replace_auto(declty->base, et);
        Type *t = ref_to(b, declty->is_rvref);
        t->name = declty->name;
        return t;
    }
    return declty;
}

bool has_auto(Type *ty) {
    for (; ty; ty = ty->base) {
        if (ty == ty_auto || ty->origin == ty_auto) return true;
        if (ty->kind != TY_PTR && ty->kind != TY_REF) return false;
    }
    return false;
}

static Type *decay_type(Type *t) {
    if (t->kind == TY_ARRAY) return pointer_to(t->base);
    if (t->kind == TY_FUNC) return pointer_to(t);
    return t;
}

// Initialize a new local of type ty from e (copy-initialization), returning the code.
static Node *init_from(Obj *var, Node *e, Token *tok) {
    Type *ty = var->ty;
    add_type(e);
    if (ty->kind == TY_REF) {
        Node *p = bind_ref(ty, e, tok);
        Obj *t = temp_of(e);
        if (t && temps_release(t)) cleanup_register(t); // the temporary lives as long as the reference
        return new_binary(ND_ASSIGN, new_var_node(var, tok), new_cast(p, ty), tok);
    }
    if (class_of(ty)) {
        e->next = NULL;
        return construct(new_unary(ND_ADDR, new_var_node(var, tok), tok), ty, e, tok);
    }
    if (ty->kind == TY_ARRAY) return NULL;
    return new_binary(ND_ASSIGN, new_var_node(var, tok), convert_to(e, ty, tok), tok);
}

static bool has_initializer_list_ctor(Class *cls, Type **elem) {
    for (Obj *f = find_method(cls, cls->name); f; f = f->overload) {
        Type *p = own_params(f);
        if (!p) continue;
        Type *pt = p->kind == TY_REF ? p->base : p;
        Class *pc = class_of(pt);
        if (pc && pc->tmpl && !strcmp(pc->tmpl->name, "initializer_list")) {
            *elem = pc->targs[0];
            return true;
        }
    }
    return false;
}

// `{a, b, c}` as a std::initializer_list<E>: a temporary array and the list object.
static Node *make_init_list(Class *cls, Type *elem, Node *items, Token *tok) {
    int n = count_args(items);
    Obj *arr = new_anon_lvar(array_of(elem, n ? n : 1));
    Node *code = NULL;
    int i = 0;
    for (Node *a = items; a;) {
        Node *next = a->next;
        a->next = NULL;
        Node *dst = new_add(new_var_node(arr, tok), new_long(i++, tok), tok);
        code = comma(code, construct(dst, elem, a, tok), tok);
        a = next;
    }
    // find the initializer_list type through the constructor's parameter
    Type *lt = NULL;
    for (Obj *f = find_method(cls, cls->name); f; f = f->overload) {
        Type *p = own_params(f);
        if (!p) continue;
        Type *pt = p->kind == TY_REF ? p->base : p;
        if (class_of(pt) && class_of(pt)->tmpl && !strcmp(class_of(pt)->tmpl->name, "initializer_list")) lt = unqual(pt);
    }
    Obj *lst = new_anon_lvar(lt);
    Member *m1 = lt->members, *m2 = m1->next;
    Node *f1 = new_unary(ND_MEMBER, new_var_node(lst, tok), tok);
    f1->member = m1;
    Node *f2 = new_unary(ND_MEMBER, new_var_node(lst, tok), tok);
    f2->member = m2;
    code = comma(code, new_binary(ND_ASSIGN, f1, new_cast(new_var_node(arr, tok), m1->ty), tok), tok);
    code = comma(code, new_binary(ND_ASSIGN, f2, new_cast(new_long(n, tok), m2->ty), tok), tok);
    return comma(code, new_var_node(lst, tok), tok);
}

static Node *brace_init(Obj *var, Token **rest, Token *tok) {
    Type *ty = var->ty;
    Class *cls = class_of(ty);
    Type *elem;
    if (cls && has_initializer_list_ctor(cls, &elem) && !equal(tok->next, "}")) {
        Node *items = parse_brace_args(rest, tok);
        Node *lst = make_init_list(cls, elem, items, tok);
        lst->next = NULL;
        return construct(new_unary(ND_ADDR, new_var_node(var, tok), tok), ty, lst, tok);
    }
    if (cls && (cls->has_user_ctor || class_needs_ctor(cls))) {
        Node *args = parse_brace_args(rest, tok);
        return construct(new_unary(ND_ADDR, new_var_node(var, tok), tok), ty, args, tok);
    }
    if (!cls && ty->kind != TY_ARRAY && ty->kind != TY_STRUCT && ty->kind != TY_UNION) {
        Node *args = parse_brace_args(rest, tok);
        if (!args) return new_binary(ND_ASSIGN, new_var_node(var, tok), new_cast(new_num(0, tok), ty), tok);
        return init_from(var, args, tok);
    }
    // an aggregate: the C initializer
    if (cls) {
        bool simple = true;
        for (Member *m = ty->members; m; m = m->next) {
            Type *mt = m->ty;
            while (mt->kind == TY_ARRAY) mt = mt->base;
            if (class_of(mt) && !class_trivially_copyable(class_of(mt))) simple = false;
        }
        if (!simple) {
            Node *args = parse_brace_args(rest, tok);
            return aggregate_init(new_unary(ND_ADDR, new_var_node(var, tok), tok), ty, args, tok);
        }
    }
    if (ty->kind == TY_ARRAY && class_of(ty->base)) {
        Node *items = parse_brace_args(rest, tok);
        Node *code = NULL;
        int i = 0;
        for (Node *a = items; a; i++) {
            Node *next = a->next;
            a->next = NULL;
            code = comma(code, construct(new_add(new_var_node(var, tok), new_long(i, tok), tok), ty->base, a, tok), tok);
            a = next;
        }
        for (; i < ty->array_len; i++)
            code = comma(code, construct(new_add(new_var_node(var, tok), new_long(i, tok), tok), ty->base, NULL, tok), tok);
        return code;
    }
    return lvar_initializer(rest, tok, var);
}

static Node *auto_init_expr(Token **rest, Token *tok, bool *paren) {
    *paren = false;
    if (equal(tok, "=")) return assign(rest, tok->next);
    if (equal(tok, "(")) {
        *paren = true;
        Node *e = assign(&tok, tok->next);
        *rest = skip(tok, ")");
        return e;
    }
    if (equal(tok, "{")) {
        Node *e = assign(&tok, tok->next);
        *rest = skip(tok, "}");
        return e;
    }
    error_tok(tok, "a variable declared 'auto' needs an initializer");
}

static Type *deduce_auto(Type *declty, Node *e) {
    add_type(e);
    Type *et = e->ty;
    Type *base = declty;
    while (base->kind == TY_PTR || base->kind == TY_REF) base = base->base;
    if (declty->kind == TY_REF) {
        // auto&: keep the referenced type, const and all
        return replace_auto(declty, et);
    }
    Type *t = decay_type(et);
    if (declty->kind != TY_PTR) t = unqual(t);
    Type *r = replace_auto(declty, t);
    return r;
}

Node *cxx_local_decl(Token **rest, Token *tok, Type *ty, VarAttr *attr, Obj *unused) {
    (void)unused;
    (void)attr;
    Token *name = ty->name;
    int mark = temps_mark();
    Node *init = NULL;
    Obj *var;
    if (has_auto(ty)) {
        bool paren;
        Node *e = auto_init_expr(&tok, tok, &paren);
        Type *nt = deduce_auto(ty, e);
        nt = copy_type(nt);
        nt->name = name;
        var = new_lvar(get_ident(name), nt);
        if (owned_temp(e) && class_of(nt) == class_of(e->ty) && nt->kind != TY_REF) {
            take_temp(e);
            init = new_binary(ND_ASSIGN, new_var_node(var, tok), e, tok);
        } else {
            init = init_from(var, e, tok);
        }
    } else {
        var = new_lvar(get_ident(name), ty);
        if (equal(tok, "=") && equal(tok->next, "{")) {
            init = brace_init(var, &tok, tok->next);
        } else if (equal(tok, "{")) {
            init = brace_init(var, &tok, tok);
        } else if (equal(tok, "=")) {
            if (ty->kind == TY_ARRAY || (ty->kind == TY_STRUCT && !ty->cls)) {
                init = lvar_initializer(&tok, tok->next, var);
            } else {
                Node *e = assign(&tok, tok->next);
                add_type(e);
                if (class_of(ty) && owned_temp(e) && class_of(e->ty) == class_of(ty)) {
                    take_temp(e);
                    init = new_binary(ND_ASSIGN, new_var_node(var, tok), e, tok);
                } else {
                    init = init_from(var, e, tok);
                }
            }
        } else if (equal(tok, "(")) {
            Node *args = parse_args(&tok, tok);
            if (class_of(ty)) {
                if (count_args(args) == 1 && class_of(args->ty) == class_of(ty) && owned_temp(args)) {
                    take_temp(args);
                    init = new_binary(ND_ASSIGN, new_var_node(var, tok), args, tok);
                } else {
                    init = construct(new_unary(ND_ADDR, new_var_node(var, tok), tok), ty, args, tok);
                }
            } else if (args) {
                init = init_from(var, args, tok);
            }
        } else {
            if (ty->kind == TY_REF) error_tok(name, "a reference must be initialized");
            Type *bt = ty;
            while (bt->kind == TY_ARRAY) bt = bt->base;
            if (class_of(bt)) init = construct(new_unary(ND_ADDR, new_var_node(var, tok), tok), ty, NULL, tok);
        }
    }
    if (var->ty->size < 0) error_tok(name, "variable has incomplete type");
    if (init) init = full_expr(init, mark);
    else temps_release(NULL), (void)0;
    cleanup_register(var);
    *rest = tok;
    if (!init) return NULL;
    add_type(init);
    return expr_stmt_of(init);
}

// --- return ---

Node *cxx_return(Node *node, Node *e, Token *tok) {
    Type *rt = current_fn->ty->return_ty;
    Node *code = NULL;
    int mark = 0;
    if (e) {
        add_type(e);
        if (rt == ty_auto || (rt->kind == TY_VOID && current_fn->ty->return_ty == ty_auto)) {
            rt = unqual(decay_type(e->ty));
            current_fn->ty->return_ty = rt;
        }
        if (rt->kind == TY_REF) {
            e = new_cast(bind_ref(rt, e, tok), rt);
        } else if (class_of(rt)) {
            if (owned_temp(e) && class_of(e->ty) == class_of(rt)) {
                take_temp(e);
            } else {
                Obj *v = new_anon_lvar(unqual(rt));
                e->next = NULL;
                prefer_move = e->kind == ND_VAR && e->var->is_local;
                Node *c = construct(new_unary(ND_ADDR, new_var_node(v, tok), tok), unqual(rt), e, tok);
                prefer_move = false;
                e = comma(c, new_var_node(v, tok), tok);
            }
        } else if (rt->kind != TY_VOID && rt->kind != TY_STRUCT && rt->kind != TY_UNION) {
            e = new_cast(convert_to(e, rt, tok), rt);
        }
        e = full_expr(e, mark);
        add_type(e);
    } else if (rt == ty_auto) {
        current_fn->ty->return_ty = ty_void;
    }
    if (ncleanups > fn_cleanup_base) {
        // evaluate the value, destroy the locals, then return it
        if (e && rt->kind != TY_VOID) {
            Obj *v = new_anon_lvar(e->ty);
            code = expr_stmt_of(new_binary(ND_ASSIGN, new_var_node(v, tok), e, tok));
            e = new_var_node(v, tok);
        } else if (e) {
            code = expr_stmt_of(e);
            e = NULL;
        }
        Node *cl = cleanup_code(fn_cleanup_base, tok);
        node->lhs = e;
        if (e) add_type(e);
        Node head = {0}, *cur = &head;
        if (code) cur = cur->next = code;
        for (Node *c = cl; c;) {
            Node *next = c->next;
            cur = cur->next = c;
            c = next;
        }
        cur = cur->next = node;
        return block_of(head.next, tok);
    }
    node->lhs = e;
    return node;
}

// --- range-based for ---

int range_for_body_depth;
Node *deref_ref_node(Node *n) { return deref_ref(n); }


Node *cxx_range_for(Token **rest, Token *tok, Node *node) {
    // tok: after `for (`; `decl : range ) body`
    VarAttr attr = {0};
    Type *basety = declspec(&tok, tok, &attr);
    Type *declty = declarator(&tok, tok, basety);
    tok = skip(tok, ":");
    int mark = temps_mark();
    Node *range = expr(&tok, tok);
    tok = skip(tok, ")");
    add_type(range);
    Token *t = declty->name;

    // auto&& __range = range
    Node *head_code = NULL;
    Obj *rv;
    if (range->ty->kind == TY_ARRAY) {
        rv = new_anon_lvar(pointer_to(range->ty->base));
        head_code = new_binary(ND_ASSIGN, new_var_node(rv, t), range, t);
        Obj *it = new_anon_lvar(pointer_to(range->ty->base));
        Obj *end = new_anon_lvar(pointer_to(range->ty->base));
        head_code = comma(head_code, new_binary(ND_ASSIGN, new_var_node(it, t), new_var_node(rv, t), t), t);
        head_code = comma(head_code, new_binary(ND_ASSIGN, new_var_node(end, t),
                                                new_add(new_var_node(rv, t), new_long(range->ty->array_len, t), t), t), t);
        node->init = expr_stmt_of(full_expr(head_code, mark));
        node->cond = new_binary(ND_NE, new_var_node(it, t), new_var_node(end, t), t);
        node->inc = new_binary(ND_ASSIGN, new_var_node(it, t), new_add(new_var_node(it, t), new_num(1, t), t), t);
        Node *elem = new_unary(ND_DEREF, new_var_node(it, t), t);
        // the loop variable, then the body
        range_for_body_depth = cleanup_depth();
        cleanup_push();
        enter_scope();
        Type *vty = has_auto(declty) ? deduce_auto(declty, elem) : declty;
        vty = copy_type(vty);
        vty->name = t;
        Obj *var = new_lvar(get_ident(t), vty);
        int m2 = temps_mark();
        Node *vinit = full_expr(init_from(var, elem, t), m2);
        cleanup_register(var);
        Node *body = node->then = NULL;
        (void)body;
        Node *blk = new_node(ND_BLOCK, t);
        blk->body = vinit ? expr_stmt_of(vinit) : NULL;
        *rest = tok;
        node->then = blk;
        node->body = blk; // the body statement is attached by the caller
        return node;
    }
    Type *rref = ref_to(range->ty, false);
    rv = new_anon_lvar(rref);
    Node *bind = new_binary(ND_ASSIGN, new_var_node(rv, t), new_cast(bind_ref(rref, range, t), rref), t);
    Obj *tmp = temp_of(range);
    if (tmp && temps_release(tmp)) cleanup_register(tmp);
    head_code = bind;
    Node *robj = new_unary(ND_DEREF, new_var_node(rv, t), t);
    add_type(robj);
    Class *rc = class_of(range->ty);
    if (!rc) error_tok(t, "cannot iterate over '%s'", type_str(range->ty));
    Node *b = call_set(&(Node){.kind = ND_OVERLOAD, .ovl = find_method(rc, "begin"), .this_addr = addr_of(robj, t)}, NULL, t);
    robj = new_unary(ND_DEREF, new_var_node(rv, t), t);
    Node *e = call_set(&(Node){.kind = ND_OVERLOAD, .ovl = find_method(rc, "end"), .this_addr = addr_of(robj, t)}, NULL, t);
    add_type(b);
    add_type(e);
    Obj *it = new_anon_lvar(unqual(b->ty));
    Obj *end = new_anon_lvar(unqual(e->ty));
    Node *i1 = class_of(it->ty) ? (take_temp(b), new_binary(ND_ASSIGN, new_var_node(it, t), b, t)) : new_binary(ND_ASSIGN, new_var_node(it, t), b, t);
    Node *i2 = class_of(end->ty) ? (take_temp(e), new_binary(ND_ASSIGN, new_var_node(end, t), e, t)) : new_binary(ND_ASSIGN, new_var_node(end, t), e, t);
    head_code = comma(head_code, comma(i1, i2, t), t);
    cleanup_register(it);
    cleanup_register(end);
    node->init = expr_stmt_of(full_expr(head_code, mark));
    Node *itn = new_var_node(it, t), *endn = new_var_node(end, t);
    add_type(itn);
    add_type(endn);
    int m3 = temps_mark();
    Node *cond = cxx_binary("!=", itn, endn, t);
    if (!cond) cond = new_binary(ND_NE, new_var_node(it, t), new_var_node(end, t), t);
    node->cond = full_expr(to_bool(cond), m3);
    Node *itn2 = new_var_node(it, t);
    add_type(itn2);
    Node *inc = cxx_unary("++", itn2, t);
    if (!inc) inc = new_binary(ND_ASSIGN, new_var_node(it, t), new_add(new_var_node(it, t), new_num(1, t), t), t);
    node->inc = full_expr(inc, m3);
    Node *itn3 = new_var_node(it, t);
    add_type(itn3);
    Node *elem = cxx_unary("*", itn3, t);
    if (!elem) elem = new_unary(ND_DEREF, new_var_node(it, t), t);
    add_type(elem);
    range_for_body_depth = cleanup_depth();
    cleanup_push();
    enter_scope();
    Type *vty = has_auto(declty) ? deduce_auto(declty, elem) : declty;
    vty = copy_type(vty);
    vty->name = t;
    Obj *var = new_lvar(get_ident(t), vty);
    int m2 = temps_mark();
    Node *vinit = init_from(var, elem, t);
    vinit = full_expr(vinit, m2);
    cleanup_register(var);
    Node *blk = new_node(ND_BLOCK, t);
    blk->body = vinit ? expr_stmt_of(vinit) : NULL;
    *rest = tok;
    node->then = blk;
    node->body = blk;
    return node;
}

// After the range-for body is parsed: close the loop variable's scope.
Node *cxx_range_for_end(Node *node, Node *body) {
    Node *blk = node->then;
    Node **p = &blk->body;
    while (*p) p = &(*p)->next;
    *p = body;
    leave_scope();
    cleanup_pop(blk);
    return node;
}

// --- constructors and destructors ---

static Node *member_addr(Node *thisn, Member *m, Token *tok) {
    Node *n = new_unary(ND_MEMBER, new_unary(ND_DEREF, thisn, tok), tok);
    n->member = m;
    return new_unary(ND_ADDR, n, tok);
}

static Node *init_member_from_tokens(Node *thisn, Member *m, Token *init, Token *tok) {
    // a default member initializer: `= expr` or `{...}`
    Token *rest;
    if (equal(init, "=") && !equal(init->next, "{")) {
        Node *e = assign(&rest, init->next);
        add_type(e);
        if (m->ty->kind == TY_REF) {
            Node *dst = new_unary(ND_MEMBER, new_unary(ND_DEREF, thisn, tok), tok);
            dst->member = m;
            return new_binary(ND_ASSIGN, dst, new_cast(bind_ref(m->ty, e, tok), m->ty), tok);
        }
        if (class_of(m->ty) && owned_temp(e) && class_of(e->ty) == class_of(m->ty)) {
            take_temp(e);
            Node *dst = new_unary(ND_MEMBER, new_unary(ND_DEREF, thisn, tok), tok);
            dst->member = m;
            return new_binary(ND_ASSIGN, dst, e, tok);
        }
        e->next = NULL;
        return construct(member_addr(thisn, m, tok), m->ty, e, tok);
    }
    Token *b = equal(init, "=") ? init->next : init;
    Node *args = parse_brace_args(&rest, b);
    return construct(member_addr(thisn, m, tok), m->ty, args, tok);
}

typedef struct {
    Token *name;
    Node *args;
    int is_list;
    Token *list_tok;
} MemInit;

Node *ctor_prologue(Obj *fn, Token *init) {
    Token *rest;
    extern Node *ctor_prologue2(Obj * fn, Token * init, Token * *rest);
    return ctor_prologue2(fn, init, &rest);
}

Node *ctor_prologue2(Obj *fn, Token *init, Token **rest) {
    Class *cls = fn->cls;
    Token *tok = init ? init : fn->tok;
    MemInit inits[64];
    int ninits = 0;
    int mark = temps_mark();
    if (init && equal(init, ":")) {
        Token *t = init->next;
        for (;;) {
            Token *name = t;
            Token *t2 = t;
            Type *bty = NULL;
            if (cxx_is_type_start(t) && !(t->kind == TK_IDENT && get_struct_member(cls->ty, t) && !equal(t->next, "<") && !equal(t->next, "::")))
                bty = cxx_type_name(&t2, t);
            if (bty) {
                t = t2;
            } else {
                t = t->next;
            }
            MemInit mi = {name, NULL, false, NULL};
            if (equal(t, "(")) mi.args = parse_args(&t, t);
            else if (equal(t, "{")) {
                mi.is_list = true;
                mi.list_tok = t;
                mi.args = parse_brace_args(&t, t);
            } else error_tok(t, "expected a member initializer");
            if (bty) {
                // a base class (or a delegating constructor)
                mi.name = NULL;
                if (bty->cls == cls) {
                    *rest = t;
                    Node *n = construct(new_this_node(tok), cls->ty, mi.args, tok);
                    return expr_stmt_of(full_expr(n, mark));
                }
                inits[ninits] = mi;
                inits[ninits].list_tok = (Token *)bty; // the base type
                inits[ninits].is_list = 2;
                ninits++;
            } else {
                inits[ninits++] = mi;
            }
            if (!equal(t, ",")) break;
            t = t->next;
        }
        *rest = t;
    }
    Node head = {0}, *cur = &head;
    Node *thisn = new_this_node(tok);
    // bases, in order
    for (Member *m = cls->ty->members; m; m = m->next) {
        if (!m->is_base) continue;
        Node *args = NULL;
        for (int i = 0; i < ninits; i++)
            if (inits[i].is_list == 2 && ((Type *)inits[i].list_tok)->cls == m->ty->cls) args = inits[i].args;
        Node *c = construct(member_addr(new_this_node(tok), m, tok), m->ty, args, tok);
        if (c) cur = cur->next = expr_stmt_of(full_expr(nonnull_tok(c, tok), mark));
    }
    // the vtable pointer
    if (cls->polymorphic && cls->vtable_var) {
        Node *vp = new_unary(ND_DEREF, new_cast(new_this_node(tok), pointer_to(pointer_to(ty_void))), tok);
        Node *tbl = new_cast(new_unary(ND_ADDR, new_var_node(cls->vtable_var, tok), tok), pointer_to(ty_void));
        cur = cur->next = expr_stmt_of(new_binary(ND_ASSIGN, vp, tbl, tok));
    }
    // members, in order
    for (Member *m = cls->ty->members; m; m = m->next) {
        if (m->is_base || (m->name && tok_is(m->name, "__vptr"))) continue;
        if (!m->name) continue;
        Node *c = NULL;
        bool found = false;
        for (int i = 0; i < ninits; i++) {
            if (inits[i].is_list == 2 || !inits[i].name || !tok_is(m->name, xstrndup(inits[i].name->loc, inits[i].name->len))) continue;
            found = true;
            Node *args = inits[i].args;
            if (m->ty->kind == TY_REF) {
                Node *dst = new_unary(ND_MEMBER, new_unary(ND_DEREF, new_this_node(tok), tok), tok);
                dst->member = m;
                c = new_binary(ND_ASSIGN, dst, new_cast(bind_ref(m->ty, args, tok), m->ty), tok);
            } else if (class_of(m->ty) && count_args(args) == 1 && owned_temp(args) && class_of(args->ty) == class_of(m->ty)) {
                take_temp(args);
                Node *dst = new_unary(ND_MEMBER, new_unary(ND_DEREF, new_this_node(tok), tok), tok);
                dst->member = m;
                c = new_binary(ND_ASSIGN, dst, args, tok);
            } else if (inits[i].is_list && class_of(m->ty)) {
                Type *elem;
                if (has_initializer_list_ctor(class_of(m->ty), &elem) && args) {
                    Node *lst = make_init_list(class_of(m->ty), elem, args, tok);
                    lst->next = NULL;
                    c = construct(member_addr(new_this_node(tok), m, tok), m->ty, lst, tok);
                } else {
                    c = construct(member_addr(new_this_node(tok), m, tok), m->ty, args, tok);
                }
            } else {
                c = construct(member_addr(new_this_node(tok), m, tok), m->ty, args, tok);
            }
        }
        if (!found) {
            if (m->init_tok) c = init_member_from_tokens(new_this_node(tok), m, m->init_tok, tok);
            else {
                Type *bt = m->ty;
                while (bt->kind == TY_ARRAY) bt = bt->base;
                if (class_of(bt)) c = construct(member_addr(new_this_node(tok), m, tok), m->ty, NULL, tok);
            }
        }
        if (c) cur = cur->next = expr_stmt_of(full_expr(nonnull_tok(c, tok), mark));
    }
    (void)thisn;
    return block_of(head.next, tok);
}

Node *dtor_epilogue(Obj *fn) {
    Class *cls = fn->cls;
    Token *tok = fn->tok;
    Node head = {0}, *cur = &head;
    // members in reverse order, then bases in reverse
    int n = 0;
    for (Member *m = cls->ty->members; m; m = m->next) n++;
    Member **ms = xcalloc(n + 1, sizeof(Member *));
    int i = 0;
    for (Member *m = cls->ty->members; m; m = m->next) ms[i++] = m;
    for (int pass = 0; pass < 2; pass++)
        for (i = n - 1; i >= 0; i--) {
            Member *m = ms[i];
            if ((pass == 0) == m->is_base) continue;
            if (m->ty->kind == TY_REF) continue;
            Node *d = destroy(member_addr(new_this_node(tok), m, tok), m->ty, tok);
            if (d) cur = cur->next = expr_stmt_of(nonnull_tok(d, tok));
        }
    return block_of(head.next, tok);
}

// --- lambdas ---

static int lambda_count;
extern Obj *parse_body_nested(Obj *fn, Token *tok, Token **rest, Scope *sc, Class *cls);

static void collect_captures(Token *body, Token *end, Token ***names, int *n) {
    int cap = 16;
    *names = xcalloc(cap, sizeof(Token *));
    *n = 0;
    for (Token *t = body; t && t != end; t = t->next) {
        if (t->kind != TK_IDENT) continue;
        VarScope *vs = find_var(t);
        if (!vs || !vs->var || !vs->var->is_local || vs->var->is_function) continue;
        if (!strcmp(vs->var->name, "this")) continue;
        // a member access `x.name` is not a capture of name
        bool dup = false;
        for (int i = 0; i < *n; i++)
            if ((*names)[i]->len == t->len && !memcmp((*names)[i]->loc, t->loc, t->len)) dup = true;
        if (dup) continue;
        if (*n == cap) *names = realloc(*names, sizeof(Token *) * (cap *= 2));
        (*names)[(*n)++] = t;
    }
}

static Node *lambda(Token **rest, Token *tok) {
    Token *start = tok;
    // captures
    bool by_ref_default = false, by_copy_default = false, capture_this = false;
    Token *t = tok->next;
    Token *explicit_caps[32];
    bool explicit_ref[32];
    int nexplicit = 0;
    while (!equal(t, "]")) {
        if (equal(t, "&") && (equal(t->next, ",") || equal(t->next, "]"))) {
            by_ref_default = true;
            t = t->next;
        } else if (equal(t, "=")) {
            by_copy_default = true;
            t = t->next;
        } else if (equal(t, "this")) {
            capture_this = true;
            t = t->next;
        } else if (equal(t, "*") && equal(t->next, "this")) {
            capture_this = true;
            t = t->next->next;
        } else {
            bool r = false;
            if (equal(t, "&")) {
                r = true;
                t = t->next;
            }
            if (nexplicit < 32) {
                explicit_caps[nexplicit] = t;
                explicit_ref[nexplicit++] = r;
            }
            t = t->next;
            if (equal(t, "=")) error_tok(t, "init-captures are not supported");
        }
        if (equal(t, ",")) t = t->next;
    }
    t = t->next;
    // parameters
    Token *params = NULL;
    if (equal(t, "(")) {
        params = t;
        t = skip_balanced(t);
    }
    while (equal(t, "mutable") || equal(t, "constexpr") || equal(t, "noexcept")) t = t->next;
    Token *ret = NULL;
    if (equal(t, "->")) {
        ret = t->next;
        while (!equal(t, "{")) t = t->next;
    }
    Token *body = t;
    Token *after = skip_balanced(body);

    // the closure class
    Type *cty = struct_type();
    Class *cls = xcalloc(1, sizeof(Class));
    cls->name = format("__lambda%d", lambda_count++);
    cls->ty = cty;
    cty->cls = cls;
    Scope *outer = enclosing_named_scope();
    cls->qname = format("%s%s", outer->qname ? outer->qname : "", cls->name);
    cls->scope = new_scope(scope, SC_CLASS);
    cls->scope->cls = cls;
    cls->scope->name = cls->name;
    cls->scope->qname = format("%s::", cls->qname);

    // captured variables become members
    Token **names;
    int ncap;
    if (by_ref_default || by_copy_default) collect_captures(body, after, &names, &ncap);
    else {
        names = xcalloc(nexplicit + 1, sizeof(Token *));
        for (int i = 0; i < nexplicit; i++) names[i] = explicit_caps[i];
        ncap = nexplicit;
    }
    Member head = {0}, *cur = &head;
    Node *inits = NULL;
    Obj *self = new_anon_lvar(cty);
    Node *ivals[64];
    int nv = 0;
    for (int i = 0; i < ncap && i < 64; i++) {
        VarScope *vs = find_var(names[i]);
        if (!vs || !vs->var) error_tok(names[i], "cannot capture '%.*s'", names[i]->len, names[i]->loc);
        bool r = by_ref_default;
        for (int k = 0; k < nexplicit; k++)
            if (explicit_caps[k]->len == names[i]->len && !memcmp(explicit_caps[k]->loc, names[i]->loc, names[i]->len)) r = explicit_ref[k];
        Obj *v = vs->var;
        Type *vt = v->ty->kind == TY_REF ? v->ty->base : v->ty;
        Member *m = xcalloc(1, sizeof(Member));
        m->ty = r ? ref_to(vt, false) : vt;
        m->name = names[i];
        m->tok = names[i];
        m->align = m->ty->align;
        cur = cur->next = m;
        ivals[nv++] = deref_ref(new_var_node(v, names[i]));
    }
    Obj *outer_this = (capture_this || by_ref_default || by_copy_default) ? this_var() : NULL;
    if (outer_this) {
        Member *m = xcalloc(1, sizeof(Member));
        m->ty = outer_this->ty;
        m->name = synth_ident("__this", start);
        m->align = 8;
        cur = cur->next = m;
    }
    int idx = 0;
    for (Member *m = head.next; m; m = m->next) m->idx = idx++;
    cty->members = head.next;
    layout_struct(cty);
    if (cty->size == 0) cty->size = 1;
    cls->complete = true;
    cls->trivial = true;
    for (Member *m = head.next; m; m = m->next)
        if (class_of(m->ty) && m->ty->kind != TY_REF && !class_trivially_copyable(class_of(m->ty))) cls->trivial = false;

    // initialize the closure
    int k = 0;
    for (Member *m = head.next; m; m = m->next) {
        Node *dst = new_unary(ND_MEMBER, new_var_node(self, start), start);
        dst->member = m;
        if (m->name && tok_is(m->name, "__this")) {
            inits = comma(inits, new_binary(ND_ASSIGN, dst, new_var_node(outer_this, start), start), start);
            continue;
        }
        Node *v = ivals[k++];
        if (m->ty->kind == TY_REF) inits = comma(inits, new_binary(ND_ASSIGN, dst, new_cast(bind_ref(m->ty, v, start), m->ty), start), start);
        else {
            v->next = NULL;
            inits = comma(inits, construct(new_unary(ND_ADDR, dst, start), m->ty, v, start), start);
        }
    }

    // operator(): parameters parsed in the class scope
    Scope *saved = scope;
    scope = cls->scope;
    Type *fty;
    Type *rt = ret ? NULL : ty_auto;
    if (ret) {
        Token *r2;
        rt = typename(&r2, ret);
    }
    if (params) {
        Token *r2;
        Token *fake = synth_ident("operator()", start);
        (void)fake;
        extern Type *cxx_func_params(Token * *rest, Token * tok, Type * ret);
        fty = cxx_func_params(&r2, params->next, rt);
    } else {
        fty = func_type(rt);
    }
    fty->fn_const = true;
    VarAttr attr = {0};
    attr.is_inline = true;
    extern Obj *cxx_declare_function_in(Scope * sc, Class * cls, Type * fty, VarAttr * attr, char *name, Token *tok, bool is_static_member);
    Obj *fn = cxx_declare_function_in(cls->scope, cls, fty, &attr, "operator()", start, false);
    fn->is_inline = true;
    fn->is_definition = true;
    // inside the body, `this` names the enclosing object: rename the closure's own `this`
    Token *rest2;
    parse_body_nested(fn, body, &rest2, cls->scope, cls);
    scope = saved;
    *rest = after;
    Node *n = comma(inits, new_var_node(self, start), start);
    if (!inits) n = new_var_node(self, start);
    add_type(n);
    return n;
}

// `(T)e` in C++.
Node *cxx_cast(Type *ty, Node *e, Token *tok) {
    add_type(e);
    if (class_of(ty)) {
        if (class_of(e->ty) == class_of(ty)) return e;
        e->next = NULL;
        return make_temp_object(ty, e, tok);
    }
    if (ty->kind == TY_REF) return new_unary(ND_DEREF, new_cast(addr_of(e, tok), pointer_to(ty->base)), tok);
    if (class_of(e->ty)) return convert_to(e, ty, tok);
    if (ty->kind == TY_PTR && e->ty->kind == TY_PTR) {
        Class *tc = class_of(ty->base), *ec = class_of(e->ty->base);
        if (tc && ec && tc != ec && derives_from(ec, tc)) return ptr_to_base(e, ec, tc, tok);
    }
    Node *n = new_cast(e, ty);
    n->tok = tok;
    return n;
}

// `x = {a, b}` and `return {a, b}`: a value of type ty from a braced list.
Node *cxx_braced_value(Type *ty, Token **rest, Token *tok) {
    ty = ty->kind == TY_REF ? ty->base : ty;
    Class *cls = class_of(ty);
    if (cls) {
        Type *elem;
        Node *items = parse_brace_args(rest, tok);
        if (has_initializer_list_ctor(cls, &elem) && items) {
            Node *lst = make_init_list(cls, elem, items, tok);
            lst->next = NULL;
            return make_temp_object(unqual(ty), lst, tok);
        }
        return make_temp_object(unqual(ty), items, tok);
    }
    Node *items = parse_brace_args(rest, tok);
    if (!items) return new_cast(new_num(0, tok), ty);
    return convert_to(items, ty, tok);
}

// The initializer of a variable (local or global) that was just declared: `= e`, `(args)`, `{args}`, or nothing.
Node *cxx_object_init(Obj *var, Token **rest, Token *tok) {
    Type *ty = var->ty;
    Node *init = NULL;
    if (equal(tok, "=") && equal(tok->next, "{")) {
        init = brace_init(var, &tok, tok->next);
    } else if (equal(tok, "{")) {
        init = brace_init(var, &tok, tok);
    } else if (equal(tok, "=")) {
        Node *e = assign(&tok, tok->next);
        add_type(e);
        if (class_of(ty) && owned_temp(e) && class_of(e->ty) == class_of(ty)) {
            take_temp(e);
            init = new_binary(ND_ASSIGN, new_var_node(var, tok), e, tok);
        } else {
            init = init_from(var, e, tok);
        }
    } else if (equal(tok, "(")) {
        Node *args = parse_args(&tok, tok);
        if (class_of(ty)) {
            if (count_args(args) == 1 && class_of(args->ty) == class_of(ty) && owned_temp(args)) {
                take_temp(args);
                init = new_binary(ND_ASSIGN, new_var_node(var, tok), args, tok);
            } else {
                init = construct(new_unary(ND_ADDR, new_var_node(var, tok), tok), ty, args, tok);
            }
        } else if (args) {
            init = init_from(var, args, tok);
        }
    } else {
        Type *bt = ty;
        while (bt->kind == TY_ARRAY) bt = bt->base;
        if (class_of(bt)) init = construct(new_unary(ND_ADDR, new_var_node(var, tok), tok), ty, NULL, tok);
    }
    *rest = tok;
    return init;
}

// The implicit copy constructor: bases and members copied from `other` in order.
Node *copy_ctor_body(Obj *fn, Obj *other) {
    Class *cls = fn->cls;
    Token *tok = fn->tok;
    Node head = {0}, *cur = &head;
    for (int pass = 0; pass < 3; pass++) {
        if (pass == 1) {
            if (cls->polymorphic && cls->vtable_var) {
                Node *vp = new_unary(ND_DEREF, new_cast(new_this_node(tok), pointer_to(pointer_to(ty_void))), tok);
                Node *tbl = new_cast(new_unary(ND_ADDR, new_var_node(cls->vtable_var, tok), tok), pointer_to(ty_void));
                cur = cur->next = expr_stmt_of(new_binary(ND_ASSIGN, vp, tbl, tok));
            }
            continue;
        }
        for (Member *m = cls->ty->members; m; m = m->next) {
            if ((pass == 0) != m->is_base) continue;
            if (m->name && tok_is(m->name, "__vptr")) continue;
            Node *src = new_unary(ND_MEMBER, new_unary(ND_DEREF, new_var_node(other, tok), tok), tok);
            src->member = m;
            add_type(src);
            Node *c;
            Type *bt = m->ty;
            while (bt->kind == TY_ARRAY) bt = bt->base;
            if (m->ty->kind == TY_REF || !class_of(bt) || class_trivially_copyable(class_of(bt))) {
                Node *dst = new_unary(ND_MEMBER, new_unary(ND_DEREF, new_this_node(tok), tok), tok);
                dst->member = m;
                c = new_binary(ND_ASSIGN, dst, src, tok);
                if (m->ty->kind == TY_ARRAY) {
                    // arrays of trivially copyable elements: copy the bytes
                    Obj *mc = c_function("memcpy", pointer_to(ty_void), pointer_to(ty_void), pointer_to(ty_void));
                    Node *args = new_cast(new_unary(ND_ADDR, dst, tok), pointer_to(ty_void));
                    args->next = new_cast(new_unary(ND_ADDR, src, tok), pointer_to(ty_void));
                    args->next->next = new_cast(new_long(m->ty->size, tok), ty_ulong);
                    mark_referenced(mc);
                    Type *fty = func_type(pointer_to(ty_void));
                    fty->params = pointer_to(ty_void);
                    fty->params->next = pointer_to(ty_void);
                    fty->params->next->next = copy_type(ty_ulong);
                    c = make_call(new_cast(new_var_node(mc, tok), pointer_to(fty)), args, tok);
                }
            } else if (m->ty->kind == TY_ARRAY) {
                error_tok(tok, "copying an array of '%s' is not supported", class_of(bt)->name);
            } else {
                src->next = NULL;
                c = construct(member_addr(new_this_node(tok), m, tok), m->ty, src, tok);
            }
            if (c) cur = cur->next = expr_stmt_of(nonnull_tok(c, tok));
        }
    }
    return block_of(head.next, tok);
}

// `auto [a, b] = e;` (tok at `&` or `[`): each name refers to a member (or element) of a hidden variable.
Node *cxx_structured_binding(Token **rest, Token *tok, Type *basety) {
    bool by_ref = false;
    if (equal(tok, "&") || equal(tok, "&&")) {
        by_ref = true;
        tok = tok->next;
    }
    tok = skip(tok, "[");
    Token *names[16];
    int n = 0;
    while (!equal(tok, "]")) {
        if (n) tok = skip(tok, ",");
        if (n == 16) error_tok(tok, "too many names");
        names[n++] = tok;
        tok = tok->next;
    }
    tok = tok->next;
    int mark = temps_mark();
    bool paren;
    Node *e = auto_init_expr(&tok, tok, &paren);
    add_type(e);
    Node *init;
    Obj *hidden;
    if (by_ref) {
        Type *rt = ref_to(e->ty, false);
        hidden = new_anon_lvar(rt);
        init = new_binary(ND_ASSIGN, new_var_node(hidden, tok), new_cast(bind_ref(rt, e, tok), rt), tok);
        Obj *t = temp_of(e);
        if (t && temps_release(t)) cleanup_register(t);
    } else {
        hidden = new_anon_lvar(unqual(decay_type(e->ty)));
        if (owned_temp(e) && class_of(e->ty)) {
            take_temp(e);
            init = new_binary(ND_ASSIGN, new_var_node(hidden, tok), e, tok);
        } else {
            init = init_from(hidden, e, tok);
        }
        cleanup_register(hidden);
    }
    Node *obj = deref_ref(new_var_node(hidden, tok));
    add_type(obj);
    Node *code = init;
    if (obj->ty->kind == TY_ARRAY) {
        for (int i = 0; i < n; i++) {
            Node *el = new_unary(ND_DEREF, new_add(obj, new_long(i, tok), tok), tok);
            add_type(el);
            Obj *v = new_lvar(get_ident(names[i]), ref_to(el->ty, false));
            code = comma(code, new_binary(ND_ASSIGN, new_var_node(v, tok), new_cast(addr_of(el, tok), v->ty), tok), tok);
        }
    } else {
        Member *m = obj->ty->members;
        for (int i = 0; i < n; i++) {
            while (m && (m->is_base || !m->name || tok_is(m->name, "__vptr"))) m = m->next;
            if (!m) error_tok(names[i], "too many names in the binding");
            Node *f = new_unary(ND_MEMBER, obj, tok);
            f->member = m;
            add_type(f);
            Type *ft = m->ty->kind == TY_REF ? m->ty : ref_to(m->ty, false);
            Obj *v = new_lvar(get_ident(names[i]), ft);
            Node *src = m->ty->kind == TY_REF ? f : new_cast(addr_of(f, tok), ft);
            code = comma(code, new_binary(ND_ASSIGN, new_var_node(v, tok), src, tok), tok);
            m = m->next;
            obj = deref_ref(new_var_node(hidden, tok));
        }
    }
    *rest = tok;
    code = full_expr(code, mark);
    add_type(code);
    return expr_stmt_of(code);
}

bool cxx_indirect_param(Type *t) {
    if (t->kind != TY_STRUCT && t->kind != TY_UNION) return false;
    Class *c = t->cls;
    return c && c->complete && !class_trivially_copyable(c);
}

// atexit(thunk) where the thunk destroys var: for function-local statics.
Node *cxx_atexit_destroy(Obj *var, Token *tok) {
    Type *bt = var->ty;
    while (bt->kind == TY_ARRAY) bt = bt->base;
    if (!bt->cls || !class_dtor(bt->cls)) return NULL;
    Obj *fn = new_global_obj(format("%s.dtor", new_unique_name()), func_type(ty_void));
    fn->is_function = true;
    fn->is_static = true;
    fn->is_definition = true;
    Obj *sf = current_fn, *sl = locals;
    current_fn = fn;
    locals = NULL;
    Node *d = destroy(new_unary(ND_ADDR, new_var_node(var, tok), tok), var->ty, tok);
    Node *b = block_of(d ? expr_stmt_of(d) : NULL, tok);
    add_type_all(b);
    fn->body = b;
    fn->alloca_bottom = new_anon_lvar(pointer_to(ty_char));
    fn->locals = locals;
    current_fn = sf;
    locals = sl;
    Obj *atexit_fn = c_function("atexit", ty_int, pointer_to(func_type(ty_void)), NULL);
    mark_referenced(atexit_fn);
    mark_referenced(fn);
    Node *arg = new_cast(new_unary(ND_ADDR, new_var_node(fn, tok), tok), pointer_to(func_type(ty_void)));
    return make_call(new_var_node(atexit_fn, tok), arg, tok);
}
