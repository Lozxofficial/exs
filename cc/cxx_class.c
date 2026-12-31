// C++ part 1: names, namespaces, mangling, classes, virtual tables, and templates.
#include "cxx.h"

Type *ty_auto;
int extern_c_depth;

Token *synth_ident(const char *s, Token *pos) {
    Token *t = xcalloc(1, sizeof(Token));
    if (pos) *t = *pos;
    t->kind = TK_IDENT;
    t->loc = (char *)s;
    t->len = (int)strlen(s);
    t->next = NULL;
    t->hideset = NULL;
    return t;
}

bool is_ctor_name(Class *cls, Token *tok);
static bool tok_is(Token *tok, const char *s) { return tok->len == (int)strlen(s) && !memcmp(tok->loc, s, tok->len); }

// --- lookup ---

static VarScope *lookup_in2(Scope *sc, Token *tok, int depth) {
    if (!sc || depth > 16) return NULL;
    VarScope *vs = hashmap_get2(&sc->vars, tok->loc, tok->len);
    if (vs) return vs;
    for (int i = 0; i < sc->nusings; i++)
        if ((vs = lookup_in2(sc->usings[i], tok, depth + 1))) return vs;
    if (sc->kind == SC_CLASS && sc->cls)
        for (int i = 0; i < sc->cls->nbases; i++)
            if ((vs = lookup_in2(sc->cls->bases[i]->scope, tok, depth + 1))) return vs;
    return NULL;
}

VarScope *lookup_in(Scope *sc, Token *tok) { return lookup_in2(sc, tok, 0); }

VarScope *cxx_find_var(Token *tok) {
    for (Scope *sc = scope; sc; sc = sc->parent) {
        VarScope *vs = lookup_in(sc, tok);
        if (vs) return vs;
    }
    return NULL;
}

// The scope a name like `A` in `A::x` refers to.
static Scope *scope_of(VarScope *vs) {
    if (!vs) return NULL;
    if (vs->ns) return vs->ns;
    if (vs->type_def && vs->type_def->cls) return vs->type_def->cls->scope;
    return NULL;
}

// nested-name-specifier: `::`? (name `::` | template-id `::`)*
// Returns the scope named (NULL for none) and the token after the last `::`.
Scope *cxx_qualifier(Token **rest, Token *tok) {
    Scope *sc = NULL;
    if (equal(tok, "::")) {
        sc = file_scope;
        tok = tok->next;
    }
    for (;;) {
        if (tok->kind != TK_IDENT) break;
        if (equal(tok->next, "::")) {
            VarScope *vs = sc ? lookup_in(sc, tok) : cxx_find_var(tok);
            Scope *found = scope_of(vs);
            if (!found) break;
            sc = found;
            tok = tok->next->next;
            continue;
        }
        if (equal(tok->next, "<")) {
            Template *t = find_template(sc, tok);
            if (!t || !t->is_class) break;
            // look ahead for `>` `::` without instantiating if it isn't qualified
            Token *e = skip_balanced(tok->next);
            if (!equal(e, "::")) break;
            Token *t2;
            Type *ty = instantiate_class(t, &t2, tok->next);
            if (!ty || !equal(t2, "::")) break;
            sc = ty->cls->scope;
            tok = t2->next;
            continue;
        }
        break;
    }
    *rest = tok;
    return sc;
}

// Skip a balanced <...>, (...), [...] or {...} starting at tok; returns the token after it.
Token *skip_balanced(Token *tok) {
    int depth = 0;
    const char *open = equal(tok, "<") ? "<" : equal(tok, "(") ? "(" : equal(tok, "[") ? "[" : "{";
    const char *close = *open == '<' ? ">" : *open == '(' ? ")" : *open == '[' ? "]" : "}";
    int paren = 0;
    for (; tok->kind != TK_EOF; tok = tok->next) {
        if (*open == '<') {
            if (equal(tok, "(") || equal(tok, "[") || equal(tok, "{")) paren++;
            else if (equal(tok, ")") || equal(tok, "]") || equal(tok, "}")) paren--;
            if (paren > 0) continue;
            if (equal(tok, "<")) depth++;
            else if (equal(tok, ">")) depth--;
            else if (equal(tok, ">>")) {
                depth -= 2;
                if (depth < 0) {
                    // `>>` closes this list and an outer one: split it
                    Token *second = copy_tok(tok);
                    second->loc++;
                    second->len = 1;
                    second->next = tok->next;
                    tok->len = 1;
                    tok->next = second;
                    return second;
                }
            } else if (equal(tok, ";")) return tok;
            if (depth == 0) return tok->next;
            continue;
        }
        if (equal(tok, open)) depth++;
        else if (equal(tok, close) && --depth == 0) return tok->next;
    }
    return tok;
}

Template *find_template(Scope *sc, Token *tok) {
    VarScope *vs = sc ? lookup_in(sc, tok) : cxx_find_var(tok);
    return vs ? vs->tmpl : NULL;
}

// A type named by a (qualified) name, a template-id, `typename`, or decltype.
Type *cxx_type_name(Token **rest, Token *tok) {
    if (equal(tok, "typename")) tok = tok->next;
    if (equal(tok, "decltype")) {
        tok = skip(tok->next, "(");
        Type *ty;
        if (equal(tok, "auto")) {
            ty = ty_auto;
            tok = tok->next;
        } else {
            Node *e = expr(&tok, tok);
            add_type(e);
            ty = e->ty;
        }
        *rest = skip(tok, ")");
        return ty;
    }
    Token *start = tok;
    Scope *sc = cxx_qualifier(&tok, tok);
    if (tok->kind != TK_IDENT) return NULL;
    VarScope *vs = sc ? lookup_in(sc, tok) : cxx_find_var(tok);
    if (!vs) return NULL;
    if (vs->tmpl && vs->tmpl->is_class && equal(tok->next, "<")) return instantiate_class(vs->tmpl, rest, tok->next);
    if (vs->type_def && equal(tok->next, "<") && vs->type_def->cls && vs->type_def->cls->tmpl)
        return instantiate_class(vs->type_def->cls->tmpl, rest, tok->next);
    if (vs->type_def) {
        *rest = tok->next;
        return vs->type_def;
    }
    (void)start;
    return NULL;
}

bool cxx_is_type_start(Token *tok) {
    static const char *kw[] = {"class", "typename", "auto", "decltype", "virtual", "explicit", "friend",
                               "constexpr", "consteval", "constinit", "mutable", "thread_local", "bool"};
    for (size_t i = 0; i < sizeof(kw) / sizeof(*kw); i++)
        if (equal(tok, kw[i])) return true;
    if (tok->kind != TK_IDENT && !equal(tok, "::")) return false;
    // a qualified or template type name
    Token *t = tok;
    Scope *sc = cxx_qualifier(&t, tok);
    if (t->kind != TK_IDENT) return false;
    VarScope *vs = sc ? lookup_in(sc, t) : cxx_find_var(t);
    if (!vs) return false;
    if (vs->type_def) return !(vs->var && vs->var->is_function && !vs->var->is_ctor) && !(vs->var && !vs->var->is_function);
    if (vs->tmpl && vs->tmpl->is_class) return equal(t->next, "<");
    return false;
}

// --- mangling (Itanium-style, without substitutions) ---

static void mangle_type(Str *s, Type *ty);

static void mangle_source_name(Str *s, const char *name) {
    // a class template instance's name is "name<args>": the args are mangled separately
    const char *lt = strchr(name, '<');
    int n = lt ? (int)(lt - name) : (int)strlen(name);
    str_printf(s, "%d%.*s", n, n, name);
}

static void mangle_template_args(Str *s, Class *cls) {
    if (!cls || !cls->tmpl) return;
    str_puts(s, "I");
    for (int i = 0; i < cls->ntargs; i++) {
        if (cls->targs[i]) mangle_type(s, cls->targs[i]);
        else str_printf(s, "Li%lldE", (long long)(intptr_t)cls->targs[i + cls->ntargs]); // values follow the types
    }
    str_puts(s, "E");
}

// The named scopes from the outermost in, as name components.
static int scope_chain(Scope *sc, Scope **out, int max) {
    int n = 0;
    for (Scope *s = sc; s; s = s->parent) {
        if (s->kind == SC_NAMESPACE && (!s->name || !*s->name)) continue;
        if (s->kind == SC_BLOCK) continue;
        if (n < max) out[n++] = s;
    }
    for (int i = 0; i < n / 2; i++) {
        Scope *t = out[i];
        out[i] = out[n - 1 - i];
        out[n - 1 - i] = t;
    }
    return n;
}

static void mangle_scope_component(Str *s, Scope *sc) {
    if (sc->kind == SC_CLASS && sc->cls) {
        mangle_source_name(s, sc->cls->name);
        mangle_template_args(s, sc->cls);
    } else {
        mangle_source_name(s, sc->name);
    }
}

static void mangle_class(Str *s, Class *cls) {
    Scope *chain[32];
    int n = scope_chain(cls->scope, chain, 32);
    if (n == 1) {
        mangle_scope_component(s, chain[0]);
        return;
    }
    str_puts(s, "N");
    for (int i = 0; i < n; i++) mangle_scope_component(s, chain[i]);
    str_puts(s, "E");
}

static void mangle_type(Str *s, Type *ty) {
    if (ty->is_const && ty->kind != TY_FUNC) str_puts(s, "K");
    switch (ty->kind) {
    case TY_VOID: str_puts(s, "v"); return;
    case TY_BOOL: str_puts(s, "b"); return;
    case TY_CHAR: str_puts(s, ty->is_unsigned ? "h" : "c"); return;
    case TY_SHORT: str_puts(s, ty->is_unsigned ? "t" : "s"); return;
    case TY_INT: str_puts(s, ty->is_unsigned ? "j" : "i"); return;
    case TY_LONG: str_puts(s, ty->is_unsigned ? "m" : "l"); return;
    case TY_FLOAT: str_puts(s, "f"); return;
    case TY_DOUBLE: str_puts(s, "d"); return;
    case TY_LDOUBLE: str_puts(s, "e"); return;
    case TY_NULLPTR: str_puts(s, "Dn"); return;
    case TY_PTR: str_puts(s, "P"); mangle_type(s, ty->base); return;
    case TY_REF: str_puts(s, ty->is_rvref ? "O" : "R"); mangle_type(s, ty->base); return;
    case TY_ARRAY: str_printf(s, "A%d_", ty->array_len < 0 ? 0 : ty->array_len); mangle_type(s, ty->base); return;
    case TY_VLA: str_puts(s, "A_"); mangle_type(s, ty->base); return;
    case TY_FUNC:
        str_puts(s, "F");
        mangle_type(s, ty->return_ty);
        if (!ty->params && !ty->is_variadic) str_puts(s, "v");
        for (Type *p = ty->params; p; p = p->next) mangle_type(s, p);
        if (ty->is_variadic) str_puts(s, "z");
        str_puts(s, "E");
        return;
    case TY_ENUM:
        if (ty->enum_name) {
            // "a::b::E"
            int parts = 0;
            for (char *p = ty->enum_name; (p = strstr(p, "::")); p += 2) parts++;
            if (parts) str_puts(s, "N");
            for (char *p = ty->enum_name; *p;) {
                char *e = strstr(p, "::");
                int n = e ? (int)(e - p) : (int)strlen(p);
                str_printf(s, "%d%.*s", n, n, p);
                if (!e) break;
                p = e + 2;
            }
            if (parts) str_puts(s, "E");
        } else {
            str_puts(s, "i");
        }
        return;
    case TY_STRUCT:
    case TY_UNION:
        if (ty->cls) mangle_class(s, ty->cls);
        else if (ty->name) str_printf(s, "%d%.*s", ty->name->len, ty->name->len, ty->name->loc);
        else str_printf(s, "%d__anon%p", 6 + (int)snprintf(NULL, 0, "%p", (void *)ty), (void *)ty);
        return;
    }
}

static const char *operator_code(const char *name) {
    static const char *ops[][2] = {
        {"operator new", "nw"}, {"operator new[]", "na"}, {"operator delete", "dl"}, {"operator delete[]", "da"},
        {"operator+=", "pL"}, {"operator-=", "mI"}, {"operator*=", "mL"}, {"operator/=", "dV"},
        {"operator%=", "rM"}, {"operator&=", "aN"}, {"operator|=", "oR"}, {"operator^=", "eO"},
        {"operator<<=", "lS"}, {"operator>>=", "rS"}, {"operator==", "eq"}, {"operator!=", "ne"},
        {"operator<=", "le"}, {"operator>=", "ge"}, {"operator<=>", "ss"}, {"operator&&", "aa"},
        {"operator||", "oo"}, {"operator++", "pp"}, {"operator--", "mm"}, {"operator->*", "pm"},
        {"operator->", "pt"}, {"operator()", "cl"}, {"operator[]", "ix"}, {"operator<<", "ls"},
        {"operator>>", "rs"}, {"operator+", "pl"}, {"operator-", "mi"}, {"operator*", "ml"},
        {"operator/", "dv"}, {"operator%", "rm"}, {"operator&", "an"}, {"operator|", "or"},
        {"operator^", "eo"}, {"operator~", "co"}, {"operator!", "nt"}, {"operator=", "aS"},
        {"operator<", "lt"}, {"operator>", "gt"}, {"operator,", "cm"},
    };
    for (size_t i = 0; i < sizeof(ops) / sizeof(*ops); i++)
        if (!strcmp(name, ops[i][0])) return ops[i][1];
    return NULL;
}

static void mangle_unqualified(Str *s, Obj *fn) {
    if (fn->is_ctor) {
        str_puts(s, "C1");
        return;
    }
    if (fn->is_dtor) {
        str_puts(s, "D1");
        return;
    }
    const char *op = operator_code(fn->name);
    if (op) {
        str_puts(s, op);
        return;
    }
    if (!strncmp(fn->name, "operator ", 9)) {
        // a conversion function
        str_puts(s, "cv");
        mangle_type(s, fn->ty->return_ty);
        return;
    }
    mangle_source_name(s, fn->name);
}

// Template arguments of a function template instance, set while one is declared.
Type **mangle_fn_targs;
int64_t *mangle_fn_vals;
int mangle_fn_nargs;

char *mangle_function(Obj *fn, Scope *sc) {
    Str s = {0};
    str_puts(&s, "_Z");
    Scope *chain[32];
    int n = scope_chain(sc, chain, 32);
    bool nested = n > 0;
    if (nested) {
        str_puts(&s, "N");
        if (fn->is_const_method) str_puts(&s, "K");
        for (int i = 0; i < n; i++) mangle_scope_component(&s, chain[i]);
    }
    mangle_unqualified(&s, fn);
    if (mangle_fn_nargs >= 0 && mangle_fn_targs) {
        str_puts(&s, "I");
        for (int i = 0; i < mangle_fn_nargs; i++) {
            if (mangle_fn_targs[i]) mangle_type(&s, mangle_fn_targs[i]);
            else str_printf(&s, "Li%lldE", (long long)mangle_fn_vals[i]);
        }
        str_puts(&s, "E");
    }
    if (nested) str_puts(&s, "E");
    if (mangle_fn_targs) mangle_type(&s, fn->ty->return_ty);
    Type *p = fn->ty->params;
    if (fn->is_method) p = p->next; // skip `this`
    if (!p && !fn->ty->is_variadic) str_puts(&s, "v");
    for (; p; p = p->next) mangle_type(&s, p);
    if (fn->ty->is_variadic) str_puts(&s, "z");
    return s.buf;
}

char *mangle_var(char *name, Scope *sc) {
    Scope *chain[32];
    int n = scope_chain(sc, chain, 32);
    if (n == 0) return name;
    Str s = {0};
    str_puts(&s, "_ZN");
    for (int i = 0; i < n; i++) mangle_scope_component(&s, chain[i]);
    mangle_source_name(&s, name);
    str_puts(&s, "E");
    return s.buf;
}

Scope *enclosing_named_scope(void) {
    for (Scope *sc = scope; sc; sc = sc->parent)
        if (sc->kind != SC_BLOCK) return sc;
    return file_scope;
}

// --- operator names in declarators ---

// After `operator`: the name of the operator function, as a synthetic identifier.
Token *cxx_operator_name(Token **rest, Token *tok) {
    Token *start = tok;
    tok = tok->next;
    char *name;
    if (equal(tok, "(") && equal(tok->next, ")")) {
        name = "operator()";
        tok = tok->next->next;
    } else if (equal(tok, "[") && equal(tok->next, "]")) {
        name = "operator[]";
        tok = tok->next->next;
    } else if (equal(tok, "new") || equal(tok, "delete")) {
        bool arr = equal(tok->next, "[") && equal(tok->next->next, "]");
        name = format("operator %.*s%s", tok->len, tok->loc, arr ? "[]" : "");
        tok = arr ? tok->next->next->next : tok->next;
    } else if (tok->kind == TK_PUNCT) {
        name = format("operator%.*s", tok->len, tok->loc);
        tok = tok->next;
        // `operator>` followed by `>=` etc. never happens: punctuators are maximal
    } else if (tok->kind == TK_STR && tok->len == 2) {
        // user-defined literal operator"" _x
        name = format("operator\"\"%.*s", tok->next->len, tok->next->loc);
        tok = tok->next->next;
    } else {
        // a conversion function: operator T
        Type *ty = declspec(&tok, tok, NULL);
        while (equal(tok, "*") || equal(tok, "&") || equal(tok, "&&")) {
            ty = equal(tok, "*") ? pointer_to(ty) : ref_to(ty, equal(tok, "&&"));
            tok = tok->next;
        }
        name = format("operator %s", type_str(ty));
        Token *t = synth_ident(name, start);
        t->ty = ty; // remembered: the return type
        *rest = tok;
        return t;
    }
    *rest = tok;
    return synth_ident(name, start);
}

// --- enums ---

Type *cxx_enum_specifier(Token **rest, Token *tok) {
    bool scoped = false;
    if (equal(tok, "class") || equal(tok, "struct")) {
        scoped = true;
        tok = tok->next;
    }
    tok = attributes(tok, NULL);
    Token *tag = NULL;
    if (tok->kind == TK_IDENT) {
        tag = tok;
        tok = tok->next;
    }
    Type *ty = enum_type();
    ty->is_unsigned = false;
    ty->scoped_enum = scoped;
    if (equal(tok, ":")) {
        Type *base = typename(&tok, tok->next);
        ty->size = base->size;
        ty->align = base->align;
        ty->is_unsigned = base->is_unsigned;
        ty->enum_base = base;
    }
    if (tag) {
        Scope *ns = enclosing_named_scope();
        ty->enum_name = format("%s%.*s", ns->qname ? ns->qname : "", tag->len, tag->loc);
    }
    if (tag && !equal(tok, "{")) {
        VarScope *vs = cxx_find_var(tag);
        if (vs && vs->type_def && vs->type_def->kind == TY_ENUM) {
            *rest = tok;
            return vs->type_def;
        }
        VarScope *n = push_scope(get_ident(tag));
        n->type_def = ty;
        n->ns = new_scope(scope, SC_NAMESPACE);
        *rest = tok;
        return ty;
    }
    tok = skip(tok, "{");
    Scope *es = new_scope(scope, SC_NAMESPACE);
    es->name = tag ? get_ident(tag) : "";
    es->qname = "";
    if (tag) {
        VarScope *n = NULL;
        VarScope *old = hashmap_get2(&scope->vars, tag->loc, tag->len);
        if (old && old->type_def && old->type_def->kind == TY_ENUM) {
            // complete a forward-declared enum
            *old->type_def = *ty;
            ty = old->type_def;
            n = old;
        } else {
            n = push_scope(get_ident(tag));
        }
        n->type_def = ty;
        n->ns = es;
    }
    int64_t val = 0;
    bool first = true;
    while (!equal(tok, "}")) {
        if (!first) {
            tok = skip(tok, ",");
            if (equal(tok, "}")) break;
        }
        first = false;
        char *name = get_ident(tok);
        tok = attributes(tok->next, NULL);
        if (equal(tok, "=")) val = const_expr(&tok, tok->next);
        VarScope *v = xcalloc(1, sizeof(VarScope));
        v->enum_ty = ty;
        v->enum_val = val;
        hashmap_put(&es->vars, name, v);
        if (!scoped) hashmap_put(&scope->vars, name, v);
        if (val > 0x7fffffffLL || val < -0x80000000LL) {
            if (!ty->enum_base) ty->size = ty->align = 8;
        }
        val++;
    }
    *rest = tok->next;
    return ty;
}

// --- classes ---

typedef struct PendingBody PendingBody;
struct PendingBody {
    PendingBody *next;
    Obj *fn;
    Token *body;  // `{`, or `:` before a constructor's initializers
    Scope *scope; // the scope to parse it in
    Class *cls;
};
static PendingBody *pending, *pending_last;

static void queue_body(Obj *fn, Token *body, Scope *sc, Class *cls) {
    PendingBody *p = xcalloc(1, sizeof(PendingBody));
    p->fn = fn;
    p->body = body;
    p->scope = sc;
    p->cls = cls;
    fn->body_queued = true;
    if (pending_last) pending_last->next = p;
    else pending = p;
    pending_last = p;
}

Type *method_this_type(Class *cls, bool is_const) {
    Type *ct = is_const ? const_of(cls->ty) : cls->ty;
    Type *t = pointer_to(ct);
    t->name = synth_ident("this", NULL);
    return t;
}

// Skip a function body (or a constructor's initializers and body).
Token *cxx_skip_body(Token *tok);
static Token *skip_body(Token *tok) { return cxx_skip_body(tok); }
Token *cxx_skip_body(Token *tok) {
    if (equal(tok, ":")) {
        while (!equal(tok, "{")) {
            if (equal(tok, "(") || equal(tok, "{") || equal(tok, "[")) {
                // a member initializer's braces are followed by `,` or the body's `{`
                Token *t = skip_balanced(tok);
                if (equal(tok, "{") && !equal(t, ",") && !equal(t, "{")) return t; // it was the body
                tok = t;
                continue;
            }
            tok = tok->next;
        }
    }
    if (equal(tok, "try")) tok = tok->next;
    tok = skip_balanced(tok);
    while (equal(tok, "catch")) tok = skip_balanced(skip_balanced(tok->next));
    return tok;
}

static bool same_params(Type *a, Type *b) {
    for (; a && b; a = a->next, b = b->next)
        if (!same_type(unqual(a), unqual(b))) return false;
    return !a && !b;
}

// The parameters after `this`.
static Type *own_params(Obj *fn) { return fn->is_method ? fn->ty->params->next : fn->ty->params; }

// Declare (or find the earlier declaration of) a function or method named `name` in scope sc.
Obj *cxx_declare_function_in(Scope *sc, Class *cls, Type *fty, VarAttr *attr, char *name, Token *tok, bool is_static_member) {
    bool is_method = cls && !is_static_member && !(attr && attr->is_static);
    // look for a redeclaration
    VarScope *vs = hashmap_get(&sc->vars, name);
    if (vs && vs->var) {
        for (Obj *f = vs->var; f; f = f->overload) {
            if (!f->is_function) continue;
            if (same_params(own_params(f), fty->params) && f->is_const_method == fty->fn_const &&
                f->ty->is_variadic == fty->is_variadic) {
                if (attr && attr->is_inline) f->is_inline = true;
                if (fty->default_args && !f->default_args) f->default_args = fty->default_args;
                return f;
            }
        }
    }
    Obj *fn = new_global_obj(name, fty);
    fn->is_function = true;
    fn->is_definition = false;
    fn->is_static = attr && attr->is_static && !cls;
    fn->is_inline = attr && (attr->is_inline || attr->is_constexpr);
    fn->cls = cls;
    fn->is_method = is_method;
    fn->is_const_method = fty->fn_const;
    fn->tok = tok;
    fn->default_args = fty->default_args;
    fn->body_scope = sc;
    if (cls && !strcmp(name, cls->name)) fn->is_ctor = true;
    if (cls && name[0] == '~') fn->is_dtor = true;
    if (!strncmp(name, "operator", 8) && !isalnum((unsigned char)name[8]) && name[8] != '_') fn->is_operator = true;
    if (is_method) {
        Type *t = copy_type(fty);
        Type *thisp = copy_type(method_this_type(cls, fty->fn_const));
        thisp->next = fty->params;
        t->params = thisp;
        fn->ty = t;
    }
    if (fn->is_ctor || fn->is_dtor) fn->ty->return_ty = ty_void;
    bool c_linkage = extern_c_depth > 0 || !strcmp(name, "main");
    if (!c_linkage && tok && tok->file && tok->file->is_system && !strstr(tok->file->name, "/c++/") && !cls) c_linkage = true;
    if (c_linkage && !cls && sc->kind == SC_NAMESPACE) {
        fn->asm_name = fty->asm_label ? fty->asm_label : name;
        fn->is_extern_c = true;
    } else {
        fn->asm_name = mangle_function(fn, sc);
    }
    if (!vs) {
        vs = xcalloc(1, sizeof(VarScope));
        hashmap_put(&sc->vars, name, vs);
    }
    if (!vs->var) vs->var = fn;
    else {
        Obj *f = vs->var;
        while (f->overload) f = f->overload;
        f->overload = fn;
    }
    return fn;
}

Obj *find_method(Class *cls, const char *name) {
    Token *t = synth_ident(name, NULL);
    VarScope *vs = lookup_in(cls->scope, t);
    return vs ? vs->var : NULL;
}

static void add_member(Class *cls, Member **cur, Member *m) {
    (void)cls;
    (*cur)->next = m;
    *cur = m;
}

bool is_ctor_name(Class *cls, Token *tok) {
    if (tok->kind != TK_IDENT) return false;
    char *base = cls->tmpl ? cls->tmpl->name : cls->name;
    return tok_is(tok, base) || tok_is(tok, cls->name);
}

// The class body's members. Methods' bodies are queued and parsed when the class is complete.
static void class_members(Token **rest, Token *tok, Class *cls, Member **cur, int *idx) {
    int access = cls->is_union || equal(tok, "struct") ? ACC_PUBLIC : ACC_PRIVATE;
    (void)access;
    while (!equal(tok, "}")) {
        if ((equal(tok, "public") || equal(tok, "private") || equal(tok, "protected")) && equal(tok->next, ":")) {
            tok = tok->next->next;
            continue;
        }
        if (consume(&tok, tok, ";")) continue;
        if (equal(tok, "static_assert") || equal(tok, "_Static_assert")) {
            tok = static_assertion(tok);
            continue;
        }
        if (equal(tok, "template")) {
            Token *t = tok->next;
            if (equal(t, "<")) t = skip_balanced(t);
            if (equal(t, "friend")) {
                tok = skip_declaration(t);
                continue;
            }
            tok = cxx_template(tok);
            continue;
        }
        if (equal(tok, "friend")) {
            extern Token *cxx_friend(Token * tok, Class * cls);
            tok = cxx_friend(tok->next, cls);
            continue;
        }
        if (equal(tok, "using")) {
            Token *t = tok->next;
            if (t->kind == TK_IDENT && equal(t->next, "=")) {
                Type *ty = typename(&tok, t->next->next);
                declare_typedef(t, ty);
                tok = skip(tok, ";");
                continue;
            }
            while (!equal(tok, ";")) tok = tok->next;
            tok = tok->next;
            continue;
        }
        if (equal(tok, "typedef")) {
            VarAttr a = {0};
            Type *bt = declspec(&tok, tok, &a);
            parse_typedef(&tok, tok, bt);
            continue;
        }

        // specifiers that may come before a constructor or destructor
        VarAttr attr = {0};
        Token *t = tok;
        for (;;) {
            if (equal(t, "explicit")) attr.is_explicit = true;
            else if (equal(t, "virtual")) attr.is_virtual = true;
            else if (equal(t, "inline")) attr.is_inline = true;
            else if (equal(t, "constexpr")) attr.is_constexpr = true;
            else if (equal(t, "static")) attr.is_static = true;
            else break;
            t = t->next;
        }
        Type *fty = NULL;
        Token *name = NULL;
        bool special = false;
        if (is_ctor_name(cls, t) && equal(t->next, "(")) {
            special = true;
            VarAttr *saved = decl_attr;
            decl_attr = &attr;
            fty = declarator(&tok, t, ty_void);
            decl_attr = saved;
            name = synth_ident(cls->name, t);
        } else if (equal(t, "~")) {
            special = true;
            VarAttr *saved = decl_attr;
            decl_attr = &attr;
            fty = declarator(&tok, t, ty_void);
            decl_attr = saved;
            name = synth_ident(format("~%s", cls->name), t);
        }
        if (special) {
            Obj *fn = cxx_declare_function_in(cls->scope, cls, fty, &attr, get_ident(name), t, false);
            if (attr.is_virtual) fn->is_virtual = true;
            if (fn->is_ctor) cls->has_user_ctor = true;
            if (fn->is_dtor) cls->has_user_dtor = true;
            if (fn->is_ctor && own_params(fn) && !own_params(fn)->next && own_params(fn)->kind == TY_REF &&
                own_params(fn)->base->cls == cls && !own_params(fn)->is_rvref)
                cls->has_user_copy = true;
            fn->is_explicit = attr.is_explicit;
            tok = attributes(tok, NULL);
            if (equal(tok, "=")) {
                if (equal(tok->next, "default")) fn->is_defaulted = true;
                else if (equal(tok->next, "delete")) fn->is_deleted = true;
                if (fn->is_defaulted && fn->is_dtor) cls->has_user_dtor = false;
                if (fn->is_defaulted && fn->is_ctor && own_params(fn)) cls->has_user_copy = false;
                tok = skip(tok->next->next, ";");
                continue;
            }
            if (equal(tok, "{") || equal(tok, ":") || equal(tok, "try")) {
                fn->is_inline = true;
                Token *body = tok;
                tok = skip_body(tok);
                queue_body(fn, body, cls->scope, cls);
                continue;
            }
            tok = skip(tok, ";");
            continue;
        }

        Type *basety = declspec(&tok, tok, &attr);
        if (!basety) continue;
        // a nested type definition alone
        if (consume(&tok, tok, ";")) {
            if ((basety->kind == TY_STRUCT || basety->kind == TY_UNION) && !basety->cls) {
                // an anonymous struct or union member
                Member *m = xcalloc(1, sizeof(Member));
                m->ty = basety;
                m->idx = (*idx)++;
                m->align = basety->align;
                add_member(cls, cur, m);
            } else if ((basety->kind == TY_STRUCT || basety->kind == TY_UNION) && basety->cls &&
                       basety->cls->name[0] == '\0') {
                Member *m = xcalloc(1, sizeof(Member));
                m->ty = basety;
                m->idx = (*idx)++;
                m->align = basety->align;
                add_member(cls, cur, m);
            }
            continue;
        }
        bool first = true;
        while (!consume(&tok, tok, ";")) {
            if (!first) tok = skip(tok, ",");
            first = false;
            VarAttr a2 = attr;
            VarAttr *saved = decl_attr;
            decl_attr = &a2;
            Type *ty = declarator(&tok, tok, basety);
            tok = attributes(tok, &a2);
            decl_attr = saved;

            if (ty->kind == TY_FUNC) {
                char *fname = get_ident(ty->name);
                if (ty->name->ty && !strncmp(fname, "operator ", 9)) ty->return_ty = ty->name->ty;
                Obj *fn = cxx_declare_function_in(cls->scope, cls, ty, &a2, fname, ty->name, a2.is_static);
                if (a2.is_virtual) fn->is_virtual = true;
                if (!strcmp(fname, "operator=") && own_params(fn) && !own_params(fn)->next) cls->has_user_assign = true;
                // virt-specifiers were recorded on the type
                if (equal(tok, "=")) {
                    if (equal(tok->next, "0")) {
                        fn->is_pure = true;
                        fn->is_virtual = true;
                        cls->is_abstract = true;
                    } else if (equal(tok->next, "default")) {
                        fn->is_defaulted = true;
                        if (!strcmp(fname, "operator=")) cls->has_user_assign = false;
                    } else if (equal(tok->next, "delete")) {
                        fn->is_deleted = true;
                    }
                    tok = tok->next->next;
                    continue;
                }
                if (equal(tok, "{") || equal(tok, "try")) {
                    fn->is_inline = true;
                    Token *body = tok;
                    tok = skip_body(tok);
                    queue_body(fn, body, cls->scope, cls);
                    break; // no `;` after a body
                }
                continue;
            }

            if (a2.is_static) {
                // a static data member: a global with a qualified name
                char *vname = get_ident(ty->name);
                Obj *var = new_global_obj(vname, ty);
                var->asm_name = mangle_var(vname, cls->scope);
                var->is_definition = false;
                var->cls = cls;
                VarScope *vs = xcalloc(1, sizeof(VarScope));
                vs->var = var;
                hashmap_put(&cls->scope->vars, vname, vs);
                if (equal(tok, "=") || equal(tok, "{")) {
                    bool brace = equal(tok, "{");
                    Token *init = brace ? tok : tok->next;
                    if (is_integer(ty) && !brace) {
                        Token *t2;
                        Node *e = assign(&t2, init);
                        if (is_const_expr(e)) {
                            vs->enum_ty = ty;
                            vs->enum_val = eval(e);
                        }
                    }
                    // an in-class initializer defines it (inline variable)
                    var->is_definition = true;
                    var->is_weak = true;
                    gvar_initializer(&tok, init, var);
                }
                continue;
            }

            Member *m = xcalloc(1, sizeof(Member));
            m->ty = ty;
            m->name = ty->name;
            m->tok = ty->name;
            m->idx = (*idx)++;
            m->align = a2.align ? a2.align : ty->align;
            if (consume(&tok, tok, ":")) {
                m->is_bitfield = true;
                m->bit_width = (int)const_expr(&tok, tok);
            }
            if (equal(tok, "=") || equal(tok, "{")) {
                m->init_tok = tok;
                if (equal(tok, "{")) tok = skip_balanced(tok);
                else {
                    int depth = 0;
                    for (tok = tok->next; tok->kind != TK_EOF; tok = tok->next) {
                        if (equal(tok, "(") || equal(tok, "{") || equal(tok, "[")) depth++;
                        else if (equal(tok, ")") || equal(tok, "}") || equal(tok, "]")) depth--;
                        else if (depth == 0 && (equal(tok, ",") || equal(tok, ";"))) break;
                    }
                }
            }
            add_member(cls, cur, m);
        }
    }
    *rest = tok->next;
}

static Member *new_base_member(Type *bty, int idx) {
    Member *m = xcalloc(1, sizeof(Member));
    m->ty = bty;
    m->is_base = true;
    m->idx = idx;
    m->align = bty->align;
    return m;
}

// The virtual functions: inherit the primary base's table, override, append.
static void build_vtable(Class *cls) {
    Class *pb = cls->nbases && cls->bases[0]->polymorphic ? cls->bases[0] : NULL;
    int n = pb ? pb->nvirt : 0;
    int cap = n + 16;
    Obj **vt = xcalloc(cap, sizeof(Obj *));
    if (pb) memcpy(vt, pb->vtable, sizeof(Obj *) * n);

    // the methods of this class, in declaration order
    for (Obj *f = globals; f; f = f->next) {
        if (!f->is_function || f->cls != cls || !f->is_method || f->is_ctor) continue;
        int slot = -1;
        for (int i = 0; i < n; i++) {
            Obj *b = vt[i];
            if (b->cls == cls) continue;
            if ((f->is_dtor && b->is_dtor) ||
                (!f->is_dtor && !b->is_dtor && !strcmp(f->name, b->name) && same_params(own_params(f), own_params(b)))) {
                slot = i;
                break;
            }
        }
        if (slot >= 0) {
            f->is_virtual = true;
            f->vindex = slot;
            vt[slot] = f;
        } else if (f->is_virtual) {
            if (n == cap) vt = realloc(vt, sizeof(Obj *) * (cap *= 2));
            f->vindex = n;
            vt[n++] = f;
        }
    }
    cls->vtable = vt;
    cls->nvirt = n;
    if (n) cls->polymorphic = true;
    cls->is_abstract = false;
    for (int i = 0; i < n; i++)
        if (vt[i]->is_pure) cls->is_abstract = true;
}

static char *pure_virtual_name = "abort";

static void emit_vtable(Class *cls) {
    if (!cls->polymorphic) return;
    Str s = {0};
    str_puts(&s, "_ZTV");
    mangle_class(&s, cls);
    Obj *var = new_global_obj(s.buf, array_of(pointer_to(ty_void), cls->nvirt));
    var->is_weak = true;
    var->init_data = xcalloc(1, cls->nvirt * 8 + 1);
    Relocation head = {0}, *cur = &head;
    for (int i = 0; i < cls->nvirt; i++) {
        Relocation *r = xcalloc(1, sizeof(Relocation));
        r->offset = i * 8;
        Obj *f = cls->vtable[i];
        if (f->is_pure) {
            c_function("abort", ty_void, NULL, NULL);
            r->label = &pure_virtual_name;
        } else {
            r->label = &f->asm_name;
            // a virtual function is used whenever its class is: it must be emitted
            if (!f->is_definition && class_dtor(cls) == f) {
            }
        }
        cur = cur->next = r;
    }
    var->rel = head.next;
    cls->vtable_var = var;
}

// The current class template instance being made (its name and type), if any.
Type *inst_type;
char *inst_name;

// class-specifier, after `class`, `struct` or `union`.
Type *cxx_class_specifier(Token **rest, Token *tok, int kind, VarAttr *attr) {
    tok = attributes(tok, attr);
    Token *tag = NULL;
    Scope *qual = NULL;
    Type *pre = inst_type;
    char *pre_name = inst_name;
    inst_type = NULL;
    inst_name = NULL;

    if (tok->kind == TK_IDENT || equal(tok, "::")) {
        Token *t = tok;
        qual = cxx_qualifier(&t, tok);
        if (t->kind == TK_IDENT) {
            tag = t;
            tok = t->next;
            if (equal(tok, "<") && !pre) {
                // a specialization `struct X<int> {`: unsupported unless explicit (handled by cxx_template)
                tok = skip_balanced(tok);
            }
        }
    }
    if (pre && equal(tok, "<")) tok = skip_balanced(tok);
    tok = attributes(tok, attr);
    if (equal(tok, "final")) tok = tok->next;

    if (!equal(tok, "{") && !equal(tok, ":")) {
        // a use or a forward declaration
        if (!tag) error_tok(tok, "expected a class name");
        VarScope *vs = qual ? lookup_in(qual, tag) : NULL;
        if (!qual) {
            if (equal(tok, ";")) vs = hashmap_get2(&scope->vars, tag->loc, tag->len);
            else vs = cxx_find_var(tag);
        }
        if (vs && vs->type_def && is_class(vs->type_def)) {
            *rest = tok;
            return vs->type_def;
        }
        if (vs && vs->tmpl) {
            *rest = tok;
            return vs->tmpl->inst && vs->tmpl->ninst ? (Type *)vs->tmpl->inst[0].made : ty_int;
        }
        Type *ty = struct_type();
        ty->kind = kind == 2 ? TY_UNION : TY_STRUCT;
        ty->size = -1;
        Class *cls = xcalloc(1, sizeof(Class));
        cls->name = get_ident(tag);
        cls->ty = ty;
        cls->is_union = kind == 2;
        Scope *outer = enclosing_named_scope();
        cls->qname = format("%s%s", outer->qname ? outer->qname : "", cls->name);
        cls->scope = new_scope(scope, SC_CLASS);
        cls->scope->cls = cls;
        cls->scope->name = cls->name;
        cls->scope->qname = format("%s::", cls->qname);
        ty->cls = cls;
        VarScope *n = push_scope(cls->name);
        n->type_def = ty;
        push_tag_scope(tag, ty);
        *rest = tok;
        return ty;
    }

    // a definition
    Type *ty = pre;
    char *name = pre_name ? pre_name : tag ? get_ident(tag) : "";
    Scope *decl_scope = qual ? qual : scope;
    if (!ty && tag) {
        VarScope *vs = hashmap_get(&decl_scope->vars, name);
        if (vs && vs->type_def && is_class(vs->type_def) && vs->type_def->size < 0) ty = vs->type_def;
    }
    Class *cls;
    if (ty && ty->cls) {
        cls = ty->cls;
    } else {
        if (!ty) ty = struct_type();
        cls = xcalloc(1, sizeof(Class));
        cls->name = name;
        ty->cls = cls;
        cls->ty = ty;
        cls->scope = new_scope(decl_scope, SC_CLASS);
        cls->scope->cls = cls;
        cls->scope->name = name;
        Scope *outer = decl_scope;
        while (outer->kind == SC_BLOCK) outer = outer->parent;
        cls->qname = format("%s%s", outer->qname ? outer->qname : "", name);
        cls->scope->qname = format("%s::", cls->qname);
        if (tag && !pre) {
            Scope *saved = scope;
            scope = decl_scope;
            VarScope *n = push_scope(name);
            n->type_def = ty;
            push_tag_scope(tag, ty);
            scope = saved;
        }
    }
    ty->kind = kind == 2 ? TY_UNION : TY_STRUCT;
    cls->is_union = kind == 2;
    ty->size = 0;
    ty->align = 1;
    // the injected class name
    VarScope *inj = xcalloc(1, sizeof(VarScope));
    inj->type_def = ty;
    if (cls->tmpl) hashmap_put(&cls->scope->vars, cls->tmpl->name, inj);
    else if (*cls->name) hashmap_put(&cls->scope->vars, cls->name, inj);

    Member head = {0}, *cur = &head;
    int idx = 0;
    if (consume(&tok, tok, ":")) {
        // base classes
        do {
            while (equal(tok, "public") || equal(tok, "private") || equal(tok, "protected") || equal(tok, "virtual"))
                tok = tok->next;
            Type *bty = cxx_type_name(&tok, tok);
            if (!bty || !bty->cls) error_tok(tok, "expected a base class");
            if (bty->size < 0) error_tok(tok, "base class has incomplete type");
            if (cls->nbases < 8) cls->bases[cls->nbases++] = bty->cls;
            add_member(cls, &cur, new_base_member(bty, idx++));
        } while (consume(&tok, tok, ","));
    }
    tok = skip(tok, "{");

    Scope *saved_scope = scope;
    Class *saved_class = current_class;
    scope = cls->scope;
    current_class = cls;
    class_members(&tok, tok, cls, &cur, &idx);
    scope = saved_scope;
    current_class = saved_class;

    // virtual functions and the vtable pointer
    for (int i = 0; i < cls->nbases; i++)
        if (cls->bases[i]->polymorphic) cls->polymorphic = true;
    for (Obj *f = globals; f; f = f->next)
        if (f->is_function && f->cls == cls && f->is_virtual) cls->polymorphic = true;
    Member *members = head.next;
    if (cls->polymorphic && !(cls->nbases && cls->bases[0]->polymorphic)) {
        Member *vp = xcalloc(1, sizeof(Member));
        vp->ty = pointer_to(pointer_to(ty_void));
        vp->name = synth_ident("__vptr", NULL);
        vp->align = 8;
        vp->next = members;
        members = vp;
    }
    int i = 0;
    for (Member *m = members; m; m = m->next) m->idx = i++;
    ty->members = members;
    if (cls->is_union) layout_union(ty);
    else layout_struct(ty);
    if (ty->size == 0) ty->size = 1;

    if (cls->polymorphic) build_vtable(cls);
    cls->complete = true;
    for (int k = 0; k < cls->ncopies; k++) {
        Type *c = cls->copies[k];
        c->size = ty->size;
        c->align = ty->align;
        c->members = ty->members;
        c->is_flexible = ty->is_flexible;
        c->kind = ty->kind;
    }
    cls->trivial = !cls->polymorphic && !cls->has_user_copy && !cls->has_user_dtor;
    if (cls->polymorphic) emit_vtable(cls);

    *rest = attributes(tok, attr);
    return ty;
}

// --- special members ---

static bool type_needs_dtor(Type *ty) {
    while (ty->kind == TY_ARRAY) ty = ty->base;
    return ty->cls && class_needs_dtor(ty->cls);
}

static bool type_needs_ctor(Type *ty) {
    while (ty->kind == TY_ARRAY) ty = ty->base;
    return ty->cls && class_needs_ctor(ty->cls);
}

bool class_needs_dtor(Class *cls) {
    if (cls->has_user_dtor) return true;
    for (Member *m = cls->ty->members; m; m = m->next)
        if (type_needs_dtor(m->ty)) return true;
    return false;
}

bool class_needs_ctor(Class *cls) {
    if (cls->polymorphic || cls->has_user_ctor) return true;
    for (Member *m = cls->ty->members; m; m = m->next) {
        if (m->init_tok) return true;
        if (type_needs_ctor(m->ty)) return true;
    }
    return false;
}

bool class_trivially_copyable(Class *cls) {
    if (cls->has_user_copy || cls->has_user_dtor) return false;
    for (Member *m = cls->ty->members; m; m = m->next) {
        Type *t = m->ty;
        while (t->kind == TY_ARRAY) t = t->base;
        if (t->cls && !class_trivially_copyable(t->cls)) return false;
    }
    return true;
}

// A synthesized special member: its body is built from nodes.
static Obj *synth_method(Class *cls, char *name, Type *param, bool is_ctor, bool is_dtor, bool is_assign) {
    Type *fty = func_type(is_assign ? ref_to(cls->ty, false) : ty_void);
    if (param) {
        Type *p = copy_type(param);
        p->name = synth_ident("other", NULL);
        p->next = NULL;
        fty->params = p;
    }
    VarAttr attr = {0};
    attr.is_inline = true;
    Obj *fn = cxx_declare_function_in(cls->scope, cls, fty, &attr, name, NULL, false);
    if (fn->is_definition || fn->body) return fn;
    fn->is_inline = true;
    fn->is_ctor = is_ctor;
    fn->is_dtor = is_dtor;
    if (is_ctor || is_dtor) fn->asm_name = mangle_function(fn, cls->scope);

    // a body built in a scope of its own
    Obj *saved_fn = current_fn;
    Obj *saved_locals = locals;
    Scope *saved_scope = scope;
    Class *saved_class = current_class;
    current_fn = fn;
    locals = NULL;
    scope = new_scope(cls->scope, SC_BLOCK);
    current_class = cls;
    // parameters, `this` first
    Obj *pv[4];
    int np = 0;
    for (Type *p = fn->ty->params; p; p = p->next) pv[np++] = NULL;
    int k = np;
    Type *ps[4];
    k = 0;
    for (Type *p = fn->ty->params; p; p = p->next) ps[k++] = p;
    for (int j = np - 1; j >= 0; j--) pv[j] = new_lvar(get_ident(ps[j]->name), ps[j]);
    fn->params = locals;
    fn->alloca_bottom = new_lvar("__alloca_size__", pointer_to(ty_char));

    Node *body = new_node(ND_BLOCK, NULL);
    if (is_ctor && param) {
        extern Node *copy_ctor_body(Obj * fn, Obj * other);
        body->body = copy_ctor_body(fn, pv[1]);
    } else if (is_ctor) {
        Node *pro = ctor_prologue(fn, NULL);
        body->body = pro;
    } else if (is_dtor) {
        body->body = dtor_epilogue(fn);
    } else if (is_assign) {
        // memberwise assignment
        Node head = {0}, *cur = &head;
        Node *thisn = new_this_node(NULL);
        for (Member *m = cls->ty->members; m; m = m->next) {
            if (m->name && tok_is(m->name, "__vptr")) continue;
            Node *dst = new_unary(ND_MEMBER, new_unary(ND_DEREF, thisn, NULL), NULL);
            dst->member = m;
            Node *src = new_unary(ND_MEMBER, new_var_node(pv[1], NULL), NULL);
            src->member = m;
            Node *a = cxx_assign(dst, src, NULL);
            cur = cur->next = new_unary(ND_EXPR_STMT, a, NULL);
        }
        Node *ret = new_node(ND_RETURN, NULL);
        ret->lhs = new_cast(thisn, pointer_to(cls->ty));
        cur = cur->next = ret;
        body->body = head.next;
    }
    fn->body = body;
    add_type_all(body);
    fn->locals = locals;
    fn->is_definition = true;
    current_fn = saved_fn;
    locals = saved_locals;
    scope = saved_scope;
    current_class = saved_class;
    return fn;
}

static Obj *user_special(Class *cls, bool want_dtor, int nparams_wanted, bool copy) {
    for (Obj *f = globals; f; f = f->next) {
        if (!f->is_function || f->cls != cls) continue;
        if (want_dtor) {
            if (f->is_dtor) return f;
            continue;
        }
        if (!f->is_ctor) continue;
        Type *p = own_params(f);
        if (copy) {
            if (p && p->kind == TY_REF && !p->is_rvref && p->base->cls == cls &&
                (!p->next || (f->default_args && f->default_args[1])))
                return f;
            continue;
        }
        int n = 0;
        for (Type *q = p; q; q = q->next) n++;
        int ndef = 0;
        if (f->default_args)
            for (int i = 0; i < n; i++)
                if (f->default_args[i]) ndef++;
        if (n - ndef == nparams_wanted) return f;
    }
    return NULL;
}

Obj *class_dtor(Class *cls) {
    Obj *u = user_special(cls, true, 0, false);
    if (u && !u->is_defaulted) return u;
    if (!class_needs_dtor(cls) && !(u && u->is_virtual)) return NULL;
    if (u && u->is_defaulted) {
        if (!u->body) {
            Obj *s = synth_method(cls, u->name, NULL, false, true, false);
            return s;
        }
        return u;
    }
    return synth_method(cls, format("~%s", cls->name), NULL, false, true, false);
}

Obj *class_default_ctor(Class *cls) {
    Obj *u = user_special(cls, false, 0, false);
    if (u && !u->is_defaulted) return u;
    if (!class_needs_ctor(cls) && !u) return NULL;
    return synth_method(cls, cls->name, NULL, true, false, false);
}

Obj *class_copy_ctor(Class *cls) {
    Obj *u = user_special(cls, false, 1, true);
    if (u && !u->is_defaulted) return u;
    if (class_trivially_copyable(cls) && !cls->polymorphic) return NULL;
    return synth_method(cls, cls->name, ref_to(const_of(cls->ty), false), true, false, false);
}

Obj *class_copy_assign(Class *cls) {
    Obj *set = find_method(cls, "operator=");
    for (Obj *f = set; f; f = f->overload) {
        Type *p = own_params(f);
        if (f->cls == cls && p && !p->next && p->kind == TY_REF && p->base->cls == cls && !p->is_rvref && !f->is_defaulted)
            return f;
    }
    if (class_trivially_copyable(cls)) return NULL;
    return synth_method(cls, "operator=", ref_to(const_of(cls->ty), false), false, false, true);
}

// The base class subobject member, and its offset, for a conversion from derived to base.
Member *find_base(Class *derived, Class *base, int *offset) {
    for (Member *m = derived->ty->members; m; m = m->next) {
        if (!m->is_base) continue;
        if (m->ty->cls == base) {
            *offset = m->offset;
            return m;
        }
        int off;
        if (find_base(m->ty->cls, base, &off)) {
            *offset = m->offset + off;
            return m;
        }
    }
    return NULL;
}

// --- method bodies ---

void parse_method_bodies(void) {
    extern Obj *parse_body_nested(Obj * fn, Token * tok, Token * *rest, Scope * sc, Class * cls);
    while (pending) {
        PendingBody *p = pending;
        pending = p->next;
        if (!pending) pending_last = NULL;
        if (p->fn->body) continue;
        Token *rest;
        p->fn->is_definition = true;
        parse_body_nested(p->fn, p->body, &rest, p->scope, p->cls);
    }
}

// Parse the queued bodies of functions that are used. Returns how many were parsed.
int parse_live_bodies(void) {
    extern Obj *parse_body_nested(Obj * fn, Token * tok, Token * *rest, Scope * sc, Class * cls);
    int n = 0;
    PendingBody **pp = &pending;
    PendingBody *last = NULL;
    // detach the list: parsing may queue more
    PendingBody *list = pending;
    pending = pending_last = NULL;
    PendingBody *keep = NULL, *keep_last = NULL;
    (void)pp;
    (void)last;
    while (list) {
        PendingBody *p = list;
        list = p->next;
        p->next = NULL;
        if (p->fn->body) continue;
        if (!p->fn->is_live) {
            if (keep_last) keep_last->next = p;
            else keep = p;
            keep_last = p;
            continue;
        }
        Token *rest;
        p->fn->is_definition = true;
        parse_body_nested(p->fn, p->body, &rest, p->scope, p->cls);
        n++;
    }
    // what was queued meanwhile goes after the kept ones
    if (keep_last) {
        keep_last->next = pending;
        if (!pending) pending_last = keep_last;
        pending = keep;
    }
    return n;
}

// A function body to parse later (templates, member functions).
void cxx_queue_body(Obj *fn, Token *body, Scope *sc, Class *cls) { queue_body(fn, body, sc, cls); }

// --- templates ---

static Template *parse_template_params(Token **rest, Token *tok) {
    Template *t = xcalloc(1, sizeof(Template));
    int cap = 4;
    t->pnames = xcalloc(cap, sizeof(char *));
    t->pis_type = xcalloc(cap, sizeof(bool));
    t->pdefault = xcalloc(cap, sizeof(Token *));
    tok = skip(tok, "<");
    while (!equal(tok, ">")) {
        if (t->nparams) tok = skip(tok, ",");
        if (t->nparams == cap) {
            cap *= 2;
            t->pnames = realloc(t->pnames, cap * sizeof(char *));
            t->pis_type = realloc(t->pis_type, cap * sizeof(bool));
            t->pdefault = realloc(t->pdefault, cap * sizeof(Token *));
        }
        int i = t->nparams++;
        t->pdefault[i] = NULL;
        if (equal(tok, "class") || equal(tok, "typename")) {
            t->pis_type[i] = true;
            tok = tok->next;
        } else if (equal(tok, "template")) {
            error_tok(tok, "template template parameters are not supported");
        } else {
            // a non-type parameter: its type, then the name
            declspec(&tok, tok, NULL);
            t->pis_type[i] = false;
        }
        if (equal(tok, "...")) {
            t->variadic = true;
            tok = tok->next;
        }
        if (tok->kind == TK_IDENT) {
            t->pnames[i] = get_ident(tok);
            tok = tok->next;
        } else {
            t->pnames[i] = format("__tparam%d", i);
        }
        if (equal(tok, "=")) {
            tok = tok->next;
            t->pdefault[i] = tok;
            int depth = 0;
            for (; tok->kind != TK_EOF; tok = tok->next) {
                if (equal(tok, "(") || equal(tok, "<") || equal(tok, "[") || equal(tok, "{")) depth++;
                else if (equal(tok, ")") || equal(tok, "]") || equal(tok, "}")) depth--;
                else if (equal(tok, ">")) {
                    if (depth == 0) break;
                    depth--;
                } else if (equal(tok, ",") && depth == 0) break;
            }
        }
    }
    *rest = tok->next;
    return t;
}

// The name a template declaration declares, and whether it is a class.
static Token *template_decl_name(Token *tok, bool *is_class, Scope **qual) {
    *qual = NULL;
    *is_class = false;
    Token *t = tok;
    while (equal(t, "inline") || equal(t, "static") || equal(t, "constexpr") || equal(t, "explicit") ||
           equal(t, "friend") || equal(t, "virtual") || equal(t, "extern") || equal(t, "__attribute__")) {
        if (equal(t, "__attribute__")) t = attributes(t, NULL);
        else t = t->next;
    }
    if ((equal(t, "class") || equal(t, "struct") || equal(t, "union"))) {
        Token *n = attributes(t->next, NULL);
        if (n->kind == TK_IDENT) {
            Token *after = n->next;
            if (equal(after, "{") || equal(after, ":") || equal(after, ";") || equal(after, "<") || equal(after, "final")) {
                *is_class = true;
                return n;
            }
        }
    }
    // a function: the identifier (or operator) right before the parameter list
    int depth = 0;
    Token *last = NULL;
    for (; t->kind != TK_EOF; t = t->next) {
        if (depth == 0 && equal(t, "(") && last) return last;
        if (equal(t, "<")) {
            t = skip_balanced(t);
            if (equal(t, "(") && last) return last;
            if (equal(t, "::")) continue;
            last = NULL;
            if (t->kind == TK_IDENT) last = t;
            continue;
        }
        if (equal(t, "operator")) {
            Token *r;
            Token *name = cxx_operator_name(&r, t);
            name->next = r;
            return name;
        }
        if (equal(t, "~") && t->next->kind == TK_IDENT) {
            last = synth_ident(format("~%.*s", t->next->len, t->next->loc), t->next);
            last->next = t->next->next;
            t = t->next;
            continue;
        }
        if (t->kind == TK_IDENT) last = t;
        if (equal(t, ";") || equal(t, "{")) break;
    }
    return NULL;
}

Token *skip_declaration(Token *tok) {
    int depth = 0;
    for (; tok->kind != TK_EOF; tok = tok->next) {
        if (equal(tok, "(") || equal(tok, "[")) depth++;
        else if (equal(tok, ")") || equal(tok, "]")) depth--;
        else if (equal(tok, "{")) {
            tok = skip_balanced(tok);
            if (depth == 0) {
                if (equal(tok, ";")) return tok->next;
                // a function body ends the declaration; a class body is followed by declarators
                Token *t = tok;
                if (t->kind == TK_IDENT || equal(t, "*")) {
                    while (!equal(t, ";")) t = t->next;
                    return t->next;
                }
                return tok;
            }
            tok = tok->next ? tok : tok;
            if (tok->kind == TK_EOF) return tok;
            // keep scanning from the token after the braces
            Token *t = tok;
            tok = t;
            if (equal(tok, ";") && depth == 0) return tok->next;
            continue;
        } else if (equal(tok, ";") && depth == 0) return tok->next;
    }
    return tok;
}

// Out-of-class member definitions of class templates: `template <class T> void V<T>::f() {...}`.
typedef struct OutDef OutDef;
struct OutDef {
    OutDef *next;
    Template *params;
    Token *decl;
};

// template-declaration, starting at `template`.
Token *cxx_template(Token *tok) {
    Token *start = tok;
    tok = tok->next;
    if (equal(tok, "<") && equal(tok->next, ">")) {
        // an explicit specialization: `template <> struct X<int> {...}` or `template <> void f<int>(...)`
        tok = tok->next->next;
        Token *t = tok;
        if (equal(t, "class") || equal(t, "struct")) {
            Token *n = t->next;
            Template *tm = find_template(NULL, n);
            if (tm && equal(n->next, "<")) {
                // instantiate with these arguments, but from this body: register the type first
                extern Type *specialize_class(Template * t, Token * *rest, Token * tok, Token * body_start);
                Token *rest;
                specialize_class(tm, &rest, n->next, t);
                return rest;
            }
        }
        // function specializations are treated as plain overloads
        return tok;
    }
    if (!equal(tok, "<")) {
        // an explicit instantiation: `template class X<int>;` or `template void f<int>(int);`
        while (!equal(tok, ";")) tok = tok->next;
        return tok->next;
    }
    Template *t = parse_template_params(&tok, tok);
    if (equal(tok, "requires")) {
        while (!equal(tok, "class") && !equal(tok, "struct") && tok->kind != TK_IDENT) tok = tok->next;
    }
    t->decl = tok;
    t->scope = scope;
    t->outer = current_class;
    bool is_class;
    Scope *qual;
    Token *name = template_decl_name(tok, &is_class, &qual);
    if (!name) error_tok(start, "cannot find the name this template declares");
    t->is_class = is_class;
    t->name = get_ident(name);

    // an out-of-class member of a class template: `V<T>::f`
    {
        Token *q = tok;
        int depth = 0;
        for (; q->kind != TK_EOF && !equal(q, "(") && !equal(q, ";") && !equal(q, "{"); q = q->next) {
            if (q->kind == TK_IDENT && equal(q->next, "<")) {
                Template *owner = find_template(NULL, q);
                Token *after = skip_balanced(q->next);
                if (owner && owner->is_class && equal(after, "::")) {
                    OutDef *od = xcalloc(1, sizeof(OutDef));
                    od->params = t;
                    od->decl = tok;
                    // keep them on the owner, in a list hung off its default args slot
                    OutDef **list = (OutDef **)&owner->next_overload;
                    (void)list;
                    extern void add_outdef(Template * owner, Template * params, Token * decl);
                    add_outdef(owner, t, tok);
                    // instances made already get the definition too
                    extern void apply_outdef_to_instances(Template * owner, Template * params, Token * decl);
                    apply_outdef_to_instances(owner, t, tok);
                    return skip_declaration(tok);
                }
                q = after;
                if (!q || q->kind == TK_EOF) break;
                if (equal(q, "(")) break;
            }
            (void)depth;
        }
    }

    Scope *target = scope;
    VarScope *vs = hashmap_get(&target->vars, t->name);
    if (!vs) {
        vs = xcalloc(1, sizeof(VarScope));
        hashmap_put(&target->vars, t->name, vs);
    }
    if (is_class) {
        if (vs->tmpl && vs->tmpl->is_class) {
            // a redeclaration, or the definition after a forward declaration
            Token *n = name->next;
            if (equal(n, "{") || equal(n, ":")) {
                vs->tmpl->decl = t->decl;
                vs->tmpl->nparams = t->nparams;
                vs->tmpl->pnames = t->pnames;
                vs->tmpl->pis_type = t->pis_type;
                for (int i = 0; i < t->nparams; i++)
                    if (t->pdefault[i] && !vs->tmpl->pdefault[i]) vs->tmpl->pdefault[i] = t->pdefault[i];
            } else {
                for (int i = 0; i < t->nparams && i < vs->tmpl->nparams; i++)
                    if (t->pdefault[i]) vs->tmpl->pdefault[i] = t->pdefault[i];
            }
        } else {
            vs->tmpl = t;
        }
    } else {
        // function templates of the same name form a chain
        t->next_overload = vs->tmpl;
        vs->tmpl = t;
    }
    return skip_declaration(tok);
}

// --- instantiation ---

typedef struct OutDefList {
    Template *owner;
    Template *params;
    Token *decl;
    struct OutDefList *next;
} OutDefList;
static OutDefList *outdefs;

void add_outdef(Template *owner, Template *params, Token *decl) {
    OutDefList *o = xcalloc(1, sizeof(OutDefList));
    o->owner = owner;
    o->params = params;
    o->decl = decl;
    o->next = outdefs;
    outdefs = o;
}

static Scope *bind_template_scope(Template *t, Type **targs, int64_t *vals, int nargs, Scope *parent) {
    Scope *sc = new_scope(parent, SC_BLOCK);
    for (int i = 0; i < t->nparams && i < nargs; i++) {
        VarScope *vs = xcalloc(1, sizeof(VarScope));
        if (t->pis_type[i]) vs->type_def = targs[i];
        else {
            vs->enum_ty = ty_long;
            vs->enum_val = vals[i];
        }
        hashmap_put(&sc->vars, t->pnames[i], vs);
    }
    return sc;
}

// Parse an out-of-class member definition for one class instance.
static void define_outdef(OutDefList *o, Class *cls) {
    Template *p = o->params;
    Scope *sc = bind_template_scope(p, cls->targs, (int64_t *)(cls->targs + cls->ntargs), cls->ntargs, cls->scope->parent);
    Scope *saved = scope;
    Class *saved_class = current_class;
    Type **saved_targs = NULL;
    (void)saved_targs;
    scope = sc;
    current_class = NULL;
    extern Token *cxx_function_definition(Token * tok, bool defer);
    cxx_function_definition(o->decl, true);
    scope = saved;
    current_class = saved_class;
}

void apply_outdef_to_instances(Template *owner, Template *params, Token *decl) {
    OutDefList o = {owner, params, decl, NULL};
    for (int i = 0; i < owner->ninst; i++) define_outdef(&o, ((Type *)owner->inst[i].made)->cls);
}

// Read template arguments `<...>` (tok is `<`), filling in defaults.
static int read_template_args(Token **rest, Token *tok, Template *t, Type ***targs_out, int64_t **vals_out) {
    int cap = t->nparams + 8;
    Type **targs = xcalloc(cap, sizeof(Type *));
    int64_t *vals = xcalloc(cap, sizeof(int64_t));
    int n = 0;
    tok = skip(tok, "<");
    while (!equal(tok, ">") && !equal(tok, ">>")) {
        if (n) tok = skip(tok, ",");
        if (n == cap) {
            cap *= 2;
            targs = realloc(targs, cap * sizeof(Type *));
            vals = realloc(vals, cap * sizeof(int64_t));
        }
        bool is_type = n < t->nparams ? t->pis_type[n] : (t->variadic ? t->pis_type[t->nparams - 1] : true);
        if (is_type || is_typename(tok)) {
            targs[n] = typename(&tok, tok);
            vals[n] = 0;
        } else {
            // a constant: parse up to `,` or `>` at depth 0
            Token *s = tok;
            int depth = 0;
            Token head = {0}, *cur = &head;
            for (; tok->kind != TK_EOF; tok = tok->next) {
                if (equal(tok, "(")) depth++;
                else if (equal(tok, ")")) depth--;
                else if (depth == 0 && (equal(tok, ",") || equal(tok, ">") || equal(tok, ">>"))) break;
                cur = cur->next = copy_tok(tok);
            }
            Token *eof = copy_tok(tok);
            eof->kind = TK_EOF;
            eof->len = 0;
            cur->next = eof;
            (void)s;
            Token *r;
            vals[n] = const_expr(&r, head.next);
            targs[n] = NULL;
        }
        n++;
    }
    if (equal(tok, ">>")) {
        // split `>>`: the first closes this list
        Token *second = copy_tok(tok);
        second->loc++;
        second->len = 1;
        second->next = tok->next;
        tok->len = 1;
        tok->next = second;
    }
    *rest = skip(tok, ">");
    // defaults
    for (int i = n; i < t->nparams; i++) {
        if (!t->pdefault[i]) {
            if (t->variadic && i == t->nparams - 1) break;
            error_tok(tok, "too few template arguments for '%s'", t->name);
        }
        Scope *sc = bind_template_scope(t, targs, vals, n, t->scope);
        Scope *saved = scope;
        scope = sc;
        Token *r;
        if (t->pis_type[i]) targs[i] = typename(&r, t->pdefault[i]);
        else vals[i] = const_expr(&r, t->pdefault[i]);
        scope = saved;
        n = i + 1;
    }
    *targs_out = targs;
    *vals_out = vals;
    return n;
}

static bool same_args(struct TemplateInst *in, Type **targs, int64_t *vals, int n) {
    if (in->nargs != n) return false;
    for (int i = 0; i < n; i++) {
        if (!in->targs[i] != !targs[i]) return false;
        if (targs[i] ? !same_type(in->targs[i], targs[i]) : in->vals[i] != vals[i]) return false;
    }
    return true;
}

static char *template_args_str(Type **targs, int64_t *vals, int n) {
    Str s = {0};
    str_puts(&s, "<");
    for (int i = 0; i < n; i++) {
        if (i) str_puts(&s, ",");
        if (targs[i]) str_puts(&s, type_str(targs[i]));
        else str_printf(&s, "%lld", (long long)vals[i]);
    }
    str_puts(&s, ">");
    return s.buf;
}

static bool has_placeholder(Type *t);

static Type *make_class_instance(Template *t, Type **targs, int64_t *vals, int n, Token *body_decl) {
    for (int i = 0; i < t->ninst; i++)
        if (same_args(&t->inst[i], targs, vals, n)) return t->inst[i].made;
    if (!t->decl) return NULL;
    bool shell = false;
    for (int i = 0; i < n; i++)
        if (targs[i] && has_placeholder(targs[i])) shell = true;
    if (shell) {
        // while deducing: a template-id over placeholders, matched by its arguments
        Type *ty = struct_type();
        ty->size = -1;
        Class *cls = xcalloc(1, sizeof(Class));
        cls->name = t->name;
        cls->tmpl = t;
        cls->ntargs = n;
        cls->targs = xcalloc(2 * n + 1, sizeof(Type *));
        for (int i = 0; i < n; i++) cls->targs[i] = targs[i];
        cls->ty = ty;
        cls->scope = new_scope(t->scope, SC_CLASS);
        cls->scope->cls = cls;
        ty->cls = cls;
        return ty;
    }

    Type *ty = struct_type();
    ty->size = -1;
    Class *cls = xcalloc(1, sizeof(Class));
    cls->name = format("%s%s", t->name, template_args_str(targs, vals, n));
    cls->tmpl = t;
    cls->ntargs = n;
    // types, then the values (stored after them as pointer-sized integers)
    cls->targs = xcalloc(2 * n + 1, sizeof(Type *));
    for (int i = 0; i < n; i++) {
        cls->targs[i] = targs[i];
        cls->targs[n + i] = (Type *)(intptr_t)vals[i];
    }
    cls->ty = ty;
    ty->cls = cls;
    Scope *outer = t->scope;
    while (outer->kind == SC_BLOCK) outer = outer->parent;
    cls->qname = format("%s%s", outer->qname ? outer->qname : "", cls->name);
    Scope *bind = bind_template_scope(t, targs, vals, n, t->scope);
    cls->scope = new_scope(bind, SC_CLASS);
    cls->scope->cls = cls;
    cls->scope->name = cls->name;
    cls->scope->qname = format("%s::", cls->qname);

    t->inst = realloc(t->inst, sizeof(*t->inst) * (t->ninst + 1));
    struct TemplateInst *in = &t->inst[t->ninst++];
    in->targs = targs;
    in->vals = vals;
    in->nargs = n;
    in->made = ty;

    // parse the class body with the parameters bound
    Scope *saved = scope;
    Class *saved_class = current_class;
    scope = bind;
    current_class = t->outer;
    Token *d = body_decl ? body_decl : t->decl;
    while (!equal(d, "class") && !equal(d, "struct") && !equal(d, "union")) d = d->next;
    int kind = equal(d, "union") ? 2 : equal(d, "class") ? 1 : 0;
    inst_type = ty;
    inst_name = cls->name;
    Token *r;
    cxx_class_specifier(&r, d->next, kind, NULL);
    scope = saved;
    current_class = saved_class;

    for (OutDefList *o = outdefs; o; o = o->next)
        if (o->owner == t) define_outdef(o, cls);
    return ty;
}

// A template-id `Name<args>` (tok is `<`): the class instance.
Type *instantiate_class(Template *t, Token **rest, Token *tok) {
    Type **targs;
    int64_t *vals;
    int n = read_template_args(rest, tok, t, &targs, &vals);
    Type *ty = make_class_instance(t, targs, vals, n, NULL);
    if (!ty) {
        // declared but not defined: an incomplete type
        ty = struct_type();
        ty->size = -1;
    }
    return ty;
}

Type *specialize_class(Template *t, Token **rest, Token *tok, Token *body_start) {
    Type **targs;
    int64_t *vals;
    Token *after;
    int n = read_template_args(&after, tok, t, &targs, &vals);
    for (int i = 0; i < t->ninst; i++)
        if (same_args(&t->inst[i], targs, vals, n)) {
            *rest = skip_declaration(body_start);
            return t->inst[i].made;
        }
    Token *saved_decl = t->decl;
    Type *ty = make_class_instance(t, targs, vals, n, body_start);
    t->decl = saved_decl;
    *rest = skip_declaration(body_start);
    return ty;
}

extern Type **mangle_fn_targs;
extern int64_t *mangle_fn_vals;
extern int mangle_fn_nargs;

// Instantiate a function template with its arguments: declare it now and parse its body later.
Obj *instantiate_function(Template *t, Type **targs, int64_t *vals, int n, Token *tok) {
    for (int i = 0; i < t->ninst; i++)
        if (same_args(&t->inst[i], targs, vals, n)) return t->inst[i].made;
    Scope *bind = bind_template_scope(t, targs, vals, n, t->scope);
    Scope *saved = scope;
    Class *saved_class = current_class;
    Obj *saved_fn = current_fn;
    Obj *saved_locals = locals;
    scope = bind;
    current_class = t->outer;
    mangle_fn_targs = targs;
    mangle_fn_vals = vals;
    mangle_fn_nargs = n;
    extern Obj *cxx_last_declared;
    cxx_last_declared = NULL;
    extern Token *cxx_function_definition(Token * tok, bool defer);
    current_fn = NULL;
    cxx_function_definition(t->decl, true);
    mangle_fn_targs = NULL;
    mangle_fn_nargs = -1;
    scope = saved;
    current_class = saved_class;
    current_fn = saved_fn;
    locals = saved_locals;
    Obj *fn = cxx_last_declared;
    if (!fn) error_tok(tok, "cannot instantiate '%s'", t->name);
    fn->is_inline = true;
    t->inst = realloc(t->inst, sizeof(*t->inst) * (t->ninst + 1));
    struct TemplateInst *in = &t->inst[t->ninst++];
    in->targs = targs;
    in->vals = vals;
    in->nargs = n;
    in->made = fn;
    return fn;
}

// --- deduction ---

// Template parameters stand for these placeholder types while a function
// template's parameter list is parsed for deduction.
static Type *placeholder[64];
static int nplaceholder;
bool deducing;

static int placeholder_index(Type *ty);

static bool has_placeholder(Type *t) {
    if (!t) return false;
    if (placeholder_index(t) >= 0) return true;
    if ((t->kind == TY_PTR || t->kind == TY_REF || t->kind == TY_ARRAY) && t->base) return has_placeholder(t->base);
    if (t->cls && t->cls->tmpl)
        for (int i = 0; i < t->cls->ntargs; i++)
            if (has_placeholder(t->cls->targs[i])) return true;
    if (t->kind == TY_FUNC) {
        if (has_placeholder(t->return_ty)) return true;
        for (Type *p = t->params; p; p = p->next)
            if (has_placeholder(p)) return true;
    }
    return false;
}

static int placeholder_index(Type *ty) {
    if (!deducing && !nplaceholder) return -1;
    for (int i = 0; i < nplaceholder; i++)
        if (placeholder[i] == ty || (ty->origin && placeholder[i] == ty->origin)) return i;
    return -1;
}

static Type *decay(Type *ty) {
    if (ty->kind == TY_ARRAY || ty->kind == TY_VLA) return pointer_to(ty->base);
    if (ty->kind == TY_FUNC) return pointer_to(ty);
    return ty;
}

static bool deduce_match(Type **out, Type *param, Type *arg) {
    if (param->kind == TY_REF) {
        param = param->base;
    } else {
        arg = decay(arg);
    }
    int i = placeholder_index(param);
    if (i >= 0) {
        Type *a = param->is_const ? unqual(arg) : arg;
        if (!param->is_const && arg->is_const && param->kind != TY_REF) a = unqual(arg);
        if (out[i] && !same_type(unqual(out[i]), unqual(a))) return false;
        if (!out[i]) out[i] = a;
        return true;
    }
    if (param->kind == TY_PTR && (arg->kind == TY_PTR || arg->kind == TY_ARRAY)) return deduce_match(out, param->base, arg->base) || true;
    if (param->kind == TY_REF && arg->kind != TY_REF) return deduce_match(out, param->base, arg);
    if (param->cls && param->cls->tmpl && arg->cls && arg->cls->tmpl == param->cls->tmpl) {
        for (int k = 0; k < param->cls->ntargs && k < arg->cls->ntargs; k++)
            if (param->cls->targs[k] && arg->cls->targs[k]) deduce_match(out, param->cls->targs[k], arg->cls->targs[k]);
        return true;
    }
    if (param->kind == TY_FUNC && arg->kind == TY_FUNC) {
        deduce_match(out, param->return_ty, arg->return_ty);
        Type *p = param->params, *a = arg->params;
        for (; p && a; p = p->next, a = a->next) deduce_match(out, p, a);
        return true;
    }
    if (param->kind == TY_PTR && param->base->kind == TY_FUNC && arg->kind == TY_PTR && arg->base->kind == TY_FUNC)
        return deduce_match(out, param->base, arg->base);
    return true;
}

// Parse the function template's parameter types with placeholders bound.
static Type *template_signature(Template *t, Type **explicit_args, int nexplicit) {
    Scope *sc = new_scope(t->scope, SC_BLOCK);
    nplaceholder = t->nparams;
    for (int i = 0; i < t->nparams; i++) {
        VarScope *vs = xcalloc(1, sizeof(VarScope));
        if (t->pis_type[i]) {
            if (i < nexplicit && explicit_args[i]) vs->type_def = explicit_args[i];
            else {
                Type *p = struct_type();
                p->size = 0;
                p->align = 1;
                p->name = synth_ident(t->pnames[i], NULL);
                placeholder[i] = p;
                vs->type_def = p;
            }
        } else {
            vs->enum_ty = ty_long;
            vs->enum_val = 0;
        }
        hashmap_put(&sc->vars, t->pnames[i], vs);
    }
    Scope *saved = scope;
    Class *saved_class = current_class;
    scope = sc;
    current_class = t->outer;
    deducing = true;
    Token *tok = t->decl;
    VarAttr attr = {0};
    while (equal(tok, "explicit") || equal(tok, "inline") || equal(tok, "constexpr") || equal(tok, "static")) tok = tok->next;
    Type *basety = t->outer && is_ctor_name(t->outer, tok) && equal(tok->next, "(") ? ty_void : declspec(&tok, tok, &attr);
    Type *ty = declarator(&tok, tok, basety);
    deducing = false;
    scope = saved;
    current_class = saved_class;
    return ty->kind == TY_FUNC ? ty : NULL;
}

Obj *deduce_and_instantiate(Template *t, Node *args, Type **explicit_args, int nexplicit, Token *tok) {
    if (t->is_class) return NULL;
    Type *sig = template_signature(t, explicit_args, nexplicit);
    if (!sig) return NULL;
    Type **out = xcalloc(t->nparams + 1, sizeof(Type *));
    int64_t *vals = xcalloc(t->nparams + 1, sizeof(int64_t));
    for (int i = 0; i < nexplicit && i < t->nparams; i++) out[i] = explicit_args[i];
    int nargs = 0;
    for (Node *a = args; a; a = a->next) nargs++;
    int nparams = 0;
    for (Type *p = sig->params; p; p = p->next) nparams++;
    if (nargs > nparams && !sig->is_variadic) return NULL;
    Type *p = sig->params;
    for (Node *a = args; a && p; a = a->next, p = p->next) {
        add_type(a);
        if (!deduce_match(out, p, a->ty)) return NULL;
    }
    for (int i = 0; i < t->nparams; i++) {
        if (out[i]) continue;
        if (!t->pis_type[i]) {
            if (t->pdefault[i]) {
                Token *r;
                vals[i] = const_expr(&r, t->pdefault[i]);
                continue;
            }
            return NULL;
        }
        if (t->pdefault[i]) {
            Scope *sc = bind_template_scope(t, out, vals, i, t->scope);
            Scope *saved = scope;
            scope = sc;
            Token *r;
            out[i] = typename(&r, t->pdefault[i]);
            scope = saved;
            continue;
        }
        return NULL;
    }
    nplaceholder = 0;
    return instantiate_function(t, out, vals, t->nparams, tok);
}
