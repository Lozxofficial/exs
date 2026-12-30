// C++ part 3: top-level declarations (namespaces, using, extern "C"),
// function definitions with qualified names, global objects with dynamic
// initialization, and friend functions.
#include "cxx.h"

Obj *cxx_last_declared;
extern Type **mangle_fn_targs;
extern int fn_cleanup_base;

static bool tok_is(Token *tok, const char *s) { return tok->len == (int)strlen(s) && !memcmp(tok->loc, s, tok->len); }

Obj *cxx_declare_function_in(Scope *sc, Class *cls, Type *fty, VarAttr *attr, char *name, Token *tok, bool is_static_member);
void cxx_queue_body(Obj *fn, Token *body, Scope *sc, Class *cls);
Token *cxx_skip_body(Token *tok);
Obj *parse_body_nested(Obj *fn, Token *tok, Token **rest, Scope *sc, Class *cls);
bool has_auto(Type *ty);
Node *cxx_object_init(Obj *var, Token **rest, Token *tok);
Node *full_expr(Node *e, int mark);
int temps_mark(void);

static Type *own_params(Obj *fn) { return fn->is_method ? fn->ty->params->next : fn->ty->params; }

static bool same_params(Type *a, Type *b) {
    for (; a && b; a = a->next, b = b->next)
        if (!same_type(unqual(a), unqual(b))) return false;
    return !a && !b;
}

// A constructor, destructor or conversion function defined outside its class: `A::A(`, `A::~A(`, `A::operator T(`.
static bool is_special_name(Token *tok) {
    if (tok->kind != TK_IDENT && !equal(tok, "::")) return false;
    Token *t = tok;
    // look ahead without instantiating anything new: only names already known
    Scope *sc = cxx_qualifier(&t, tok);
    if (!sc || sc->kind != SC_CLASS || !sc->cls) return false;
    Class *c = sc->cls;
    if (equal(t, "~")) return true;
    if (equal(t, "operator")) {
        // a conversion function has no return type before it
        Token *n = t->next;
        return n->kind == TK_IDENT || n->kind == TK_KEYWORD;
    }
    if (t->kind == TK_IDENT && equal(t->next, "(")) {
        if (tok_is(t, c->name)) return true;
        if (c->tmpl && tok_is(t, c->tmpl->name)) return true;
    }
    return false;
}

static Obj *find_member_decl(Class *cls, char *name, Type *ty) {
    VarScope *vs = hashmap_get(&cls->scope->vars, name);
    if (!vs) return NULL;
    for (Obj *f = vs->var; f; f = f->overload)
        if (f->is_function && f->cls == cls && same_params(own_params(f), ty->params) && f->is_const_method == ty->fn_const)
            return f;
    return NULL;
}

// A function declarator has been parsed (ty): declare it, and parse or queue its body.
static Token *cxx_function2(Token *tok, Type *ty, VarAttr *attr, bool defer) {
    if (!ty->name) error_tok(ty->name_pos, "function name omitted");
    Scope *sc = ty->qual ? ty->qual : scope;
    Class *cls = sc->kind == SC_CLASS ? sc->cls : NULL;
    if (!cls && !ty->qual && current_class && !current_fn && mangle_fn_targs) cls = current_class; // a member template
    char *name = get_ident(ty->name);
    if (ty->name->ty && !strncmp(name, "operator ", 9)) ty->return_ty = ty->name->ty;
    Obj *fn;
    if (cls) {
        if (cls->tmpl && !strcmp(name, cls->tmpl->name)) name = cls->name;
        if (name[0] == '~' && cls->tmpl && !strcmp(name + 1, cls->tmpl->name)) name = format("~%s", cls->name);
        fn = find_member_decl(cls, name, ty);
        if (!fn) fn = cxx_declare_function_in(cls->scope, cls, ty, attr, name, ty->name, attr->is_static);
    } else {
        Scope *dsc = sc;
        if (dsc->kind == SC_BLOCK && current_fn) {
            while (dsc->kind != SC_NAMESPACE) dsc = dsc->parent;
            fn = cxx_declare_function_in(dsc, NULL, ty, attr, name, ty->name, false);
            // visible in the block too
            VarScope *vs = hashmap_get(&scope->vars, name);
            if (!vs) {
                vs = xcalloc(1, sizeof(VarScope));
                hashmap_put(&scope->vars, name, vs);
            }
            if (!vs->var) vs->var = fn;
        } else {
            fn = cxx_declare_function_in(dsc, NULL, ty, attr, name, ty->name, false);
        }
    }
    cxx_last_declared = fn;
    if (attr->is_virtual) fn->is_virtual = true;
    if (attr->is_weak) fn->is_weak = true;
    if (attr->is_used) fn->is_used_attr = true;
    if (attr->is_ctor) fn->is_ctor_attr = true;
    if (attr->alias) {
        fn->alias_of = attr->alias;
        fn->is_definition = true;
    }

    if (equal(tok, ";")) return tok->next;
    if (equal(tok, ",")) {
        // more declarators: `int f(int), g(char);`
        while (consume(&tok, tok, ",")) {
            Type *basety = ty->return_ty;
            VarAttr a2 = *attr;
            Type *t2 = declarator(&tok, tok, basety);
            if (t2->kind == TY_FUNC) {
                Scope *s2 = t2->qual ? t2->qual : scope;
                cxx_declare_function_in(s2, NULL, t2, &a2, get_ident(t2->name), t2->name, false);
            }
        }
        return skip(tok, ";");
    }
    if (equal(tok, "=")) {
        if (equal(tok->next, "default")) fn->is_defaulted = true;
        else if (equal(tok->next, "delete")) fn->is_deleted = true;
        tok = tok->next->next;
        return skip(tok, ";");
    }
    if (!equal(tok, "{") && !equal(tok, ":") && !equal(tok, "try")) error_tok(tok, "expected a function body");

    // a definition: the parameter names are this declarator's
    if (fn->body || (fn->is_definition && !fn->alias_of && fn->body_queued)) {
        if (fn->is_inline || mangle_fn_targs) return cxx_skip_body(tok);
        error_tok(ty->name, "redefinition of '%s'", fn->name);
    }
    Type *rt = fn->ty->return_ty;
    if (fn->is_method) {
        Type *t = copy_type(ty);
        Type *thisp = copy_type(fn->ty->params);
        thisp->next = ty->params;
        t->params = thisp;
        t->fn_const = fn->is_const_method;
        fn->ty = t;
    } else {
        fn->ty = ty;
    }
    if (fn->is_ctor || fn->is_dtor) fn->ty->return_ty = ty_void;
    else if (rt != ty_auto && ty->return_ty == ty_auto) fn->ty->return_ty = rt;
    if (attr->is_inline || attr->is_constexpr) fn->is_inline = true;
    fn->is_definition = true;
    if (!fn->default_args && ty->default_args) fn->default_args = ty->default_args;
    fn->is_root = !fn->is_inline && !mangle_fn_targs;
    if (fn->is_used_attr || fn->is_ctor_attr) fn->is_root = true;

    Scope *bsc = scope;
    if (cls) {
        if (scope != cls->scope && scope->kind == SC_BLOCK) {
            bsc = new_scope(cls->scope, SC_BLOCK);
            bsc->vars = scope->vars;
        } else {
            bsc = cls->scope;
        }
    } else if (ty->qual) {
        bsc = ty->qual;
    }
    if (defer && !has_auto(fn->ty->return_ty)) {
        fn->body_queued = true;
        cxx_queue_body(fn, tok, bsc, cls);
        return cxx_skip_body(tok);
    }
    Token *rest;
    parse_body_nested(fn, tok, &rest, bsc, cls);
    return rest;
}

static Token *cxx_function(Token *tok, Type *basety, VarAttr *attr, bool defer) {
    VarAttr *saved = decl_attr;
    decl_attr = attr;
    Type *ty = declarator(&tok, tok, basety);
    tok = attributes(tok, attr);
    decl_attr = saved;
    if (ty->kind != TY_FUNC) error_tok(ty->name_pos, "expected a function");
    return cxx_function2(tok, ty, attr, defer);
}

static Token *leading_specifiers(Token *tok, VarAttr *attr) {
    for (;;) {
        if (equal(tok, "inline")) attr->is_inline = true;
        else if (equal(tok, "constexpr")) attr->is_constexpr = true;
        else if (equal(tok, "explicit")) attr->is_explicit = true;
        else if (equal(tok, "virtual")) attr->is_virtual = true;
        else if (equal(tok, "static")) attr->is_static = true;
        else if (equal(tok, "friend")) attr->is_friend = true;
        else if (equal(tok, "__attribute__")) {
            tok = attributes(tok, attr);
            continue;
        } else break;
        tok = tok->next;
    }
    return tok;
}

static Token *global_variable_cxx(Token *tok, Type *basety, VarAttr *attr);

// A declaration in a template (function, member function, or static data member), with its parameters bound.
Token *cxx_function_definition(Token *tok, bool defer) {
    VarAttr attr = {0};
    Token *t = leading_specifiers(tok, &attr);
    if (equal(t, "extern")) {
        attr.is_extern = true;
        t = t->next;
    }
    if (is_special_name(t)) return cxx_function(t, ty_void, &attr, defer);
    extern bool is_ctor_name(Class * cls, Token * tok);
    if (current_class && is_ctor_name(current_class, t) && equal(t->next, "(")) return cxx_function(t, ty_void, &attr, defer);
    Type *basety = declspec(&t, t, &attr);
    if (is_function(t)) return cxx_function(t, basety, &attr, defer);
    return global_variable_cxx(t, basety, &attr);
}

// --- global objects ---

static Obj *ginit_fn, *gdtor_fn;
static Node ginit_head, *ginit_cur;
static Obj **gdtors;
static int ngdtors, capgdtors;
static Obj *ginit_saved_fn, *ginit_saved_locals;

static void ginit_enter(void) {
    if (!ginit_fn) {
        ginit_fn = new_global_obj("__cxx_global_init", func_type(ty_void));
        ginit_fn->is_function = true;
        ginit_fn->is_static = true;
        ginit_fn->is_definition = true;
        ginit_fn->is_ctor_attr = true;
        ginit_fn->is_root = true;
        ginit_cur = &ginit_head;
        ginit_head.next = NULL;
    }
    ginit_saved_fn = current_fn;
    ginit_saved_locals = locals;
    current_fn = ginit_fn;
    locals = ginit_fn->locals;
}

static void ginit_leave(void) {
    ginit_fn->locals = locals;
    current_fn = ginit_saved_fn;
    locals = ginit_saved_locals;
}

static void ginit_add(Node *e) {
    if (!e) return;
    add_type(e);
    Node *s = new_unary(ND_EXPR_STMT, e, e->tok);
    ginit_cur = ginit_cur->next = s;
}

static void gdtor_add(Obj *var) {
    Type *t = var->ty;
    while (t->kind == TY_ARRAY) t = t->base;
    if (!t->cls || !class_dtor(t->cls)) return;
    if (ngdtors == capgdtors) gdtors = realloc(gdtors, sizeof(Obj *) * (capgdtors = capgdtors ? capgdtors * 2 : 16));
    gdtors[ngdtors++] = var;
}

static bool needs_dynamic_init(Type *ty) {
    while (ty->kind == TY_ARRAY) ty = ty->base;
    if (!ty->cls) return false;
    return class_needs_ctor(ty->cls) || class_dtor(ty->cls) || ty->cls->has_user_ctor;
}

static Token *global_variable_cxx(Token *tok, Type *basety, VarAttr *attr) {
    bool first = true;
    while (!consume(&tok, tok, ";")) {
        if (!first) tok = skip(tok, ",");
        first = false;
        VarAttr a = *attr;
        a.asm_label = NULL;
        VarAttr *saved = decl_attr;
        decl_attr = &a;
        Type *ty = declarator(&tok, tok, basety);
        tok = attributes(tok, &a);
        decl_attr = saved;
        if (!ty->name) error_tok(ty->name_pos, "variable name omitted");
        if (ty->kind == TY_FUNC) {
            Scope *s2 = ty->qual ? ty->qual : scope;
            Obj *fn = cxx_declare_function_in(s2, s2->kind == SC_CLASS ? s2->cls : NULL, ty, &a, get_ident(ty->name), ty->name, a.is_static);
            cxx_last_declared = fn;
            continue;
        }
        char *name = get_ident(ty->name);
        Obj *var = NULL;
        if (ty->qual) {
            VarScope *vs = hashmap_get(&ty->qual->vars, name);
            if (!vs || !vs->var) error_tok(ty->name, "'%s' is not declared in that scope", name);
            var = vs->var;
            if (ty->kind == TY_ARRAY && var->ty->kind == TY_ARRAY && var->ty->array_len < 0) var->ty = ty;
            var->is_definition = true;
            var->is_weak = !!mangle_fn_targs || (var->cls && var->cls->tmpl);
        } else {
            Scope *sc = scope;
            while (sc->kind == SC_BLOCK) sc = sc->parent;
            VarScope *vs = hashmap_get(&sc->vars, name);
            if (vs && vs->var && !vs->var->is_function && !vs->var->is_local) {
                var = vs->var;
                if (var->ty->kind == TY_ARRAY && var->ty->array_len < 0 && ty->kind == TY_ARRAY && ty->array_len >= 0) var->ty = ty;
                if (!a.is_extern) {
                    var->is_definition = true;
                    var->is_tentative = false;
                }
            } else {
                Type *vty = ty;
                if (has_auto(ty)) vty = ty_int; // replaced below
                var = new_global_obj(name, vty);
                bool c_link = extern_c_depth > 0 || (ty->name->file && ty->name->file->is_system && !strstr(ty->name->file->name, "/c++/"));
                var->asm_name = (sc == file_scope || c_link) ? name : mangle_var(name, sc);
                if (a.asm_label) var->asm_name = a.asm_label;
                if (!vs) {
                    vs = xcalloc(1, sizeof(VarScope));
                    hashmap_put(&sc->vars, name, vs);
                }
                vs->var = var;
                var->is_definition = !a.is_extern;
                var->is_static = a.is_static;
                var->is_tls = a.is_tls;
                var->is_tentative = false;
                if (a.align) var->align = a.align;
                // namespace-scope const objects have internal linkage
                if (ty->is_const && !a.is_extern && !a.is_inline && sc->kind == SC_NAMESPACE) var->is_static = true;
            }
            if (scope != sc) {
                VarScope *v2 = xcalloc(1, sizeof(VarScope));
                v2->var = var;
                hashmap_put(&scope->vars, name, v2);
            }
        }
        if (a.is_inline || (a.is_constexpr && ty->qual)) var->is_weak = true;
        if (a.is_weak) var->is_weak = true;

        bool has_init = equal(tok, "=") || equal(tok, "(") || equal(tok, "{");
        if (!has_init) {
            if (has_auto(ty)) error_tok(ty->name, "'auto' needs an initializer");
            if (var->is_definition && needs_dynamic_init(var->ty)) {
                ginit_enter();
                int m = temps_mark();
                Token *r;
                ginit_add(full_expr(cxx_object_init(var, &r, tok), m));
                ginit_leave();
                gdtor_add(var);
            }
            continue;
        }
        var->is_definition = true;
        var->is_tentative = false;
        if (has_auto(ty) || needs_dynamic_init(ty)) {
            ginit_enter();
            int m = temps_mark();
            if (has_auto(ty)) {
                // the type comes from the initializer
                Token *r;
                Token *start = equal(tok, "=") ? tok->next : tok;
                Node *e = assign(&r, equal(tok, "(") || equal(tok, "{") ? tok->next : start);
                add_type(e);
                Type *et = e->ty;
                if (et->kind == TY_ARRAY) et = pointer_to(et->base);
                var->ty = ty->is_const ? const_of(unqual(et)) : unqual(et);
                var->align = var->ty->align;
                ginit_leave();
                if (!needs_dynamic_init(var->ty) && is_const_expr(e)) {
                    gvar_initializer(&tok, start, var);
                    continue;
                }
                ginit_enter();
            }
            Node *init = cxx_object_init(var, &tok, tok);
            ginit_add(full_expr(init, m));
            ginit_leave();
            gdtor_add(var);
            continue;
        }
        if (equal(tok, "=") && !equal(tok->next, "{") && ty->kind != TY_ARRAY && !(ty->kind == TY_STRUCT || ty->kind == TY_UNION)) {
            // a constant, or code that runs at startup
            ginit_enter();
            Token *r;
            int m = temps_mark();
            Node *e = assign(&r, tok->next);
            add_type(e);
            char **label = NULL;
            bool constant = is_const_expr(e) || (e->ty->kind == TY_PTR && is_const_expr_or_addr(e));
            (void)label;
            if (constant) {
                ginit_leave();
                gvar_initializer(&tok, tok->next, var);
                continue;
            }
            Node *n = new_binary(ND_ASSIGN, new_var_node(var, tok), new_cast(e, var->ty), tok);
            ginit_add(full_expr(n, m));
            ginit_leave();
            tok = r;
            continue;
        }
        if (equal(tok, "(")) {
            ginit_enter();
            int m = temps_mark();
            Node *init = cxx_object_init(var, &tok, tok);
            ginit_add(full_expr(init, m));
            ginit_leave();
            continue;
        }
        if (equal(tok, "{")) {
            // T x{...}: as `= {...}`
            gvar_initializer(&tok, tok, var);
            continue;
        }
        gvar_initializer(&tok, tok->next, var);
    }
    return tok;
}

// --- namespaces and using ---

Token *cxx_top_level(Token *tok);

static Scope *find_namespace_path(Token **rest, Token *tok) {
    Scope *sc = NULL;
    if (equal(tok, "::")) {
        sc = file_scope;
        tok = tok->next;
    }
    for (;;) {
        VarScope *vs = sc ? lookup_in(sc, tok) : cxx_find_var(tok);
        if (!vs || !vs->ns) error_tok(tok, "unknown namespace '%.*s'", tok->len, tok->loc);
        sc = vs->ns;
        tok = tok->next;
        if (!equal(tok, "::")) break;
        tok = tok->next;
    }
    *rest = tok;
    return sc;
}

static Token *namespace_def(Token *tok, bool is_inline) {
    tok = tok->next;
    tok = attributes(tok, NULL);
    Scope *saved = scope;
    if (equal(tok, "{")) {
        // an unnamed namespace: its names are visible in the enclosing one
        tok = tok->next;
        while (!equal(tok, "}")) tok = cxx_top_level(tok);
        return tok->next;
    }
    if (equal(tok->next, "=")) {
        Token *name = tok;
        Token *t;
        Scope *target = find_namespace_path(&t, tok->next->next);
        VarScope *vs = push_scope(get_ident(name));
        vs->ns = target;
        return skip(t, ";");
    }
    for (;;) {
        if (equal(tok, "inline")) tok = tok->next;
        char *name = get_ident(tok);
        VarScope *vs = hashmap_get(&scope->vars, name);
        if (!vs) {
            vs = xcalloc(1, sizeof(VarScope));
            hashmap_put(&scope->vars, name, vs);
        }
        if (!vs->ns) {
            Scope *ns = new_scope(scope, SC_NAMESPACE);
            ns->name = name;
            ns->qname = format("%s%s::", scope->qname ? scope->qname : "", name);
            vs->ns = ns;
            if (!strcmp(name, "std") && scope == file_scope) {
                // the C library's names are std's too (<cstdio> etc.)
                ns->usings = realloc(ns->usings, sizeof(Scope *) * (ns->nusings + 1));
                ns->usings[ns->nusings++] = file_scope;
            }
            if (is_inline) {
                scope->usings = realloc(scope->usings, sizeof(Scope *) * (scope->nusings + 1));
                scope->usings[scope->nusings++] = ns;
            }
        }
        scope = vs->ns;
        tok = tok->next;
        if (!equal(tok, "::")) break;
        tok = tok->next;
    }
    tok = attributes(tok, NULL);
    tok = skip(tok, "{");
    while (!equal(tok, "}")) tok = cxx_top_level(tok);
    scope = saved;
    return tok->next;
}

static Token *using_decl(Token *tok) {
    tok = tok->next;
    if (equal(tok, "namespace")) {
        Token *t;
        Scope *ns = find_namespace_path(&t, tok->next);
        scope->usings = realloc(scope->usings, sizeof(Scope *) * (scope->nusings + 1));
        scope->usings[scope->nusings++] = ns;
        return skip(t, ";");
    }
    if (tok->kind == TK_IDENT && (equal(tok->next, "=") || equal(tok->next, "["))) {
        Token *name = tok;
        Token *t = attributes(tok->next, NULL);
        Type *ty = typename(&t, skip(t, "="));
        declare_typedef(name, ty);
        return skip(t, ";");
    }
    if (equal(tok, "typename")) tok = tok->next;
    Token *t = tok;
    Scope *q = cxx_qualifier(&t, tok);
    if (!q) error_tok(tok, "expected a qualified name");
    Token *name = t;
    if (equal(t, "operator")) name = cxx_operator_name(&t, t);
    else t = t->next;
    VarScope *vs = lookup_in(q, name);
    if (!vs) error_tok(name, "'%.*s' is not declared", name->len, name->loc);
    VarScope *mine = hashmap_get2(&scope->vars, name->loc, name->len);
    if (mine && mine != vs && mine->var && vs->var) {
        // merge an overload set: append the other functions
        Obj *f = mine->var;
        while (f->overload) f = f->overload;
        if (f != vs->var) f->overload = vs->var;
    } else {
        hashmap_put2(&scope->vars, name->loc, name->len, vs);
    }
    return skip(t, ";");
}

Token *cxx_top_level(Token *tok) {
    if (consume(&tok, tok, ";")) return tok;
    if (equal(tok, "namespace")) return namespace_def(tok, false);
    if (equal(tok, "inline") && equal(tok->next, "namespace")) return namespace_def(tok->next, true);
    if (equal(tok, "using")) return using_decl(tok);
    if (equal(tok, "extern") && tok->next->kind == TK_STR) {
        bool is_c = tok->next->str && !strcmp(tok->next->str, "C");
        tok = tok->next->next;
        int saved = extern_c_depth;
        extern_c_depth = is_c ? extern_c_depth + 1 : 0;
        if (equal(tok, "{")) {
            tok = tok->next;
            while (!equal(tok, "}")) tok = cxx_top_level(tok);
            tok = tok->next;
        } else {
            tok = cxx_top_level(tok);
        }
        extern_c_depth = saved;
        return tok;
    }
    if (equal(tok, "template")) return cxx_template(tok);
    if (equal(tok, "static_assert") || equal(tok, "_Static_assert")) return static_assertion(tok);
    if ((equal(tok, "asm") || equal(tok, "__asm__") || equal(tok, "__asm")) && equal(tok->next, "(")) return top_level_decl(tok);

    VarAttr attr = {0};
    tok = attributes(tok, &attr);
    if (equal(tok, "[") && equal(tok->next, "[")) tok = attributes(tok, &attr);
    VarAttr pre = attr;
    Token *s = leading_specifiers(tok, &pre);
    if (is_special_name(s)) return cxx_function(s, ty_void, &pre, false);
    Token *t;
    Type *basety = declspec(&t, tok, &attr);
    if (!basety) return t;
    if (attr.is_typedef) {
        parse_typedef(&t, t, basety);
        return t;
    }
    if (consume(&t, t, ";")) return t;
    if (is_function(t)) return cxx_function(t, basety, &attr, false);
    return global_variable_cxx(t, basety, &attr);
}

// --- friends ---

// `friend` declarations in a class body (tok after `friend`). Friend functions belong to the enclosing namespace.
Token *cxx_friend(Token *tok, Class *cls) {
    VarAttr attr = {0};
    tok = leading_specifiers(tok, &attr);
    if ((equal(tok, "class") || equal(tok, "struct")) && !equal(tok->next->next, "{")) {
        while (!equal(tok, ";")) tok = tok->next;
        return tok->next;
    }
    Type *basety = declspec(&tok, tok, &attr);
    if (consume(&tok, tok, ";")) return tok;
    VarAttr *saved = decl_attr;
    decl_attr = &attr;
    Type *ty = declarator(&tok, tok, basety);
    decl_attr = saved;
    tok = attributes(tok, &attr);
    if (ty->kind != TY_FUNC || ty->qual) {
        while (!equal(tok, ";") && !equal(tok, "{")) tok = tok->next;
        if (equal(tok, "{")) return cxx_skip_body(tok);
        return tok->next;
    }
    Scope *ns = cls->scope;
    while (ns->kind != SC_NAMESPACE) ns = ns->parent;
    char *name = get_ident(ty->name);
    if (ty->name->ty && !strncmp(name, "operator ", 9)) ty->return_ty = ty->name->ty;
    Obj *fn = cxx_declare_function_in(ns, NULL, ty, &attr, name, ty->name, false);
    if (equal(tok, "{")) {
        if (fn->is_definition || fn->body_queued) return cxx_skip_body(tok);
        fn->ty = ty;
        fn->is_inline = true;
        fn->is_definition = true;
        fn->body_queued = true;
        if (ty->default_args) fn->default_args = ty->default_args;
        cxx_queue_body(fn, tok, cls->scope, NULL);
        return cxx_skip_body(tok);
    }
    return skip(tok, ";");
}

// --- the end of the translation unit ---

void mark_live_all(void);
int parse_live_bodies(void);

void cxx_finish(void) {
    // parse the bodies of member functions and template instances that are used
    for (;;) {
        mark_live_all();
        if (!parse_live_bodies()) break;
    }
    if (ginit_fn) {
        if (ngdtors) {
            // destroy the global objects at exit, in reverse
            gdtor_fn = new_global_obj("__cxx_global_fini", func_type(ty_void));
            gdtor_fn->is_function = true;
            gdtor_fn->is_static = true;
            gdtor_fn->is_definition = true;
            Obj *sf = current_fn, *sl = locals;
            current_fn = gdtor_fn;
            locals = NULL;
            Node head = {0}, *cur = &head;
            for (int i = ngdtors - 1; i >= 0; i--) {
                Node *d = destroy(new_unary(ND_ADDR, new_var_node(gdtors[i], NULL), NULL), gdtors[i]->ty, gdtors[i]->ty->name);
                if (d) {
                    add_type(d);
                    cur = cur->next = new_unary(ND_EXPR_STMT, d, d->tok);
                }
            }
            Node *b = new_node(ND_BLOCK, NULL);
            b->body = head.next;
            gdtor_fn->body = b;
            add_type_all(b);
            gdtor_fn->alloca_bottom = new_anon_lvar(pointer_to(ty_char));
            gdtor_fn->locals = locals;
            current_fn = sf;
            locals = sl;
            ginit_enter();
            Obj *atexit_fn = c_function("atexit", ty_int, pointer_to(func_type(ty_void)), NULL);
            mark_referenced(atexit_fn);
            mark_referenced(gdtor_fn);
            Node *arg = new_cast(new_unary(ND_ADDR, new_var_node(gdtor_fn, NULL), NULL), pointer_to(func_type(ty_void)));
            Node *call = make_call(new_var_node(atexit_fn, NULL), arg, NULL);
            ginit_add(call);
            ginit_leave();
        }
        Obj *sf = current_fn, *sl = locals;
        current_fn = ginit_fn;
        locals = ginit_fn->locals;
        ginit_fn->alloca_bottom = new_anon_lvar(pointer_to(ty_char));
        ginit_fn->locals = locals;
        current_fn = sf;
        locals = sl;
        Node *b = new_node(ND_BLOCK, NULL);
        b->body = ginit_head.next;
        ginit_fn->body = b;
        add_type_all(b);
        ginit_fn = NULL;
        gdtor_fn = NULL;
        ngdtors = 0;
        // bodies used only from the initializers
        for (;;) {
            mark_live_all();
            if (!parse_live_bodies()) break;
        }
    }
}

// A function declared in a block.
Token *cxx_local_function(Token *tok, Type *basety, VarAttr *attr) { return cxx_function(tok, basety, attr, false); }

Token *cxx_using_in_block(Token *tok) { return using_decl(tok); }
