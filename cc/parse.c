// The C parser, part 1: scopes, declarations, types, and the top level.
//
// The parser is recursive descent and builds a typed tree (cc.h's Node and
// Obj). It follows the C11 grammar with the GNU extensions that exs's own
// sources use: statement expressions, typeof, __attribute__, labels as
// values, case ranges, inline asm, and __builtin_* functions. Expressions
// are in expr.c, statements and function bodies in stmt.c, and
// initializers in init.c.
#include "cxx.h"

Scope *scope;
Scope *file_scope;
Obj *locals;
Obj *globals;
Obj *current_fn;
Class *current_class;
StringArray toplevel_asm;

static HashMap functions;    // name -> Obj of every function declared
StringArray global_refs;     // functions referenced from global initializers
static Obj *last_global;

// --- scopes ---

Scope *new_scope(Scope *parent, int kind) {
    Scope *sc = xcalloc(1, sizeof(Scope));
    sc->parent = parent;
    sc->kind = kind;
    return sc;
}

void enter_scope(void) { scope = new_scope(scope, SC_BLOCK); }

void leave_scope(void) { scope = scope->parent; }

VarScope *find_var_in(Scope *sc, Token *tok) { return hashmap_get2(&sc->vars, tok->loc, tok->len); }

VarScope *scope_lookup(Scope *sc, Token *tok) { return find_var_in(sc, tok); }

VarScope *find_var(Token *tok) {
    if (cplusplus) return cxx_find_var(tok);
    for (Scope *sc = scope; sc; sc = sc->parent) {
        VarScope *vs = find_var_in(sc, tok);
        if (vs) return vs;
    }
    return NULL;
}

static Type *find_tag(Token *tok) {
    for (Scope *sc = scope; sc; sc = sc->parent) {
        Type *ty = hashmap_get2(&sc->tags, tok->loc, tok->len);
        if (ty) return ty;
    }
    return NULL;
}

VarScope *push_scope(char *name) {
    VarScope *sc = xcalloc(1, sizeof(VarScope));
    hashmap_put(&scope->vars, name, sc);
    return sc;
}

void push_tag_scope(Token *tok, Type *ty) { hashmap_put2(&scope->tags, tok->loc, tok->len, ty); }

static Type *find_typedef(Token *tok) {
    if (tok->kind == TK_IDENT) {
        VarScope *sc = find_var(tok);
        if (sc && cplusplus && sc->var && sc->var->is_function && !sc->var->is_ctor) return NULL;
        if (sc && cplusplus && sc->var && !sc->var->is_function) return NULL;
        if (sc) return sc->type_def;
    }
    return NULL;
}

// --- nodes and objects ---

Node *new_node(NodeKind kind, Token *tok) {
    Node *node = xcalloc(1, sizeof(Node));
    node->kind = kind;
    node->tok = tok;
    return node;
}

Node *new_binary(NodeKind kind, Node *lhs, Node *rhs, Token *tok) {
    Node *node = new_node(kind, tok);
    node->lhs = lhs;
    node->rhs = rhs;
    return node;
}

Node *new_unary(NodeKind kind, Node *expr, Token *tok) {
    Node *node = new_node(kind, tok);
    node->lhs = expr;
    return node;
}

Node *new_num(int64_t val, Token *tok) {
    Node *node = new_node(ND_NUM, tok);
    node->val = val;
    return node;
}

Node *new_typed_num(int64_t val, Type *ty, Token *tok) {
    Node *node = new_num(val, tok);
    node->ty = ty;
    return node;
}

Node *new_long(int64_t val, Token *tok) { return new_typed_num(val, ty_long, tok); }

Node *new_ulong(long val, Token *tok) { return new_typed_num(val, ty_ulong, tok); }

Node *new_var_node(Obj *var, Token *tok) {
    Node *node = new_node(ND_VAR, tok);
    node->var = var;
    return node;
}

Node *new_cast(Node *expr, Type *ty) {
    add_type(expr);
    Node *node = xcalloc(1, sizeof(Node));
    node->kind = ND_CAST;
    node->tok = expr->tok;
    node->lhs = expr;
    node->ty = copy_type(ty);
    return node;
}

Obj *new_var(char *name, Type *ty) {
    Obj *var = xcalloc(1, sizeof(Obj));
    var->name = name;
    var->asm_name = name;
    var->ty = ty;
    var->align = ty->align;
    push_scope(name)->var = var;
    return var;
}

Obj *new_lvar(char *name, Type *ty) {
    Obj *var = new_var(name, ty);
    var->is_local = true;
    var->next = locals;
    locals = var;
    return var;
}

Obj *new_anon_lvar(Type *ty) {
    Obj *var = xcalloc(1, sizeof(Obj));
    var->name = var->asm_name = "";
    var->ty = ty;
    var->align = ty->align;
    var->is_local = true;
    var->next = locals;
    locals = var;
    return var;
}

// Globals are kept in declaration order.
Obj *new_global_obj(char *name, Type *ty) {
    Obj *var = xcalloc(1, sizeof(Obj));
    var->name = var->asm_name = name;
    var->ty = ty;
    var->align = ty->align;
    var->is_definition = true;
    if (last_global) last_global->next = var;
    else globals = var;
    last_global = var;
    return var;
}

Obj *new_gvar(char *name, Type *ty) {
    Obj *var = new_global_obj(name, ty);
    push_scope(name)->var = var;
    return var;
}

bool globals_contains(Obj *var) {
    for (Obj *v = globals; v; v = v->next)
        if (v == var) return true;
    return false;
}

char *new_unique_name(void) {
    static int id = 0;
    return format(".L..%d", id++);
}

Obj *new_anon_gvar(Type *ty) {
    Obj *var = new_global_obj(new_unique_name(), ty);
    var->is_static = true;
    return var;
}

Obj *new_string_literal(char *p, Type *ty) {
    Obj *var = new_anon_gvar(ty);
    var->init_data = p;
    var->is_rodata = true;
    return var;
}

char *get_ident(Token *tok) {
    if (tok->kind != TK_IDENT) error_tok(tok, "expected an identifier");
    return xstrndup(tok->loc, tok->len);
}

Token *copy_tok(Token *tok) {
    Token *t = xcalloc(1, sizeof(Token));
    *t = *tok;
    t->next = NULL;
    return t;
}

Obj *find_func(char *name) { return hashmap_get(&functions, name); }

static HashMap by_asm; // asm name -> function, for liveness

void mark_referenced(Obj *fn) {
    if (current_fn) strarray_push(&current_fn->refs, fn->asm_name);
    else strarray_push(&global_refs, fn->asm_name);
}

// --- attributes ---

static Token *attribute_list(Token *tok, VarAttr *attr) {
    // __attribute__ (( a, b(args), ... ))
    tok = skip(tok, "(");
    tok = skip(tok, "(");
    bool first = true;
    while (!equal(tok, ")")) {
        if (!first) tok = skip(tok, ",");
        first = false;
        if (equal(tok, ")")) break;
        char *name = xstrndup(tok->loc, tok->len);
        // allow __name__ spellings
        size_t n = strlen(name);
        if (n > 4 && !strncmp(name, "__", 2) && !strcmp(name + n - 2, "__")) {
            name[n - 2] = 0;
            name += 2;
        }
        tok = tok->next;
        if (!strcmp(name, "packed")) {
            attr->is_packed = true;
        } else if (!strcmp(name, "aligned")) {
            if (equal(tok, "(")) {
                attr->align = (int)const_expr(&tok, tok->next);
                tok = skip(tok, ")");
            } else {
                attr->align = 16;
            }
            continue;
        } else if (!strcmp(name, "weak")) {
            attr->is_weak = true;
        } else if (!strcmp(name, "noreturn")) {
            attr->is_noreturn = true;
        } else if (!strcmp(name, "constructor")) {
            attr->is_ctor = true;
        } else if (!strcmp(name, "used")) {
            attr->is_used = true;
        } else if (!strcmp(name, "alias") && equal(tok, "(") && tok->next->kind == TK_STR) {
            attr->alias = tok->next->str;
            tok = skip(tok->next->next, ")");
            continue;
        }
        if (equal(tok, "(")) {
            // skip the arguments of an attribute we don't use
            int depth = 0;
            do {
                if (equal(tok, "(")) depth++;
                else if (equal(tok, ")")) depth--;
                tok = tok->next;
            } while (depth > 0);
        }
    }
    tok = skip(tok, ")");
    return skip(tok, ")");
}

static VarAttr scratch_attr;

// Attributes and asm labels that may follow a declarator or a type.
Token *attributes(Token *tok, VarAttr *attr) {
    if (!attr) attr = &scratch_attr;
    for (;;) {
        if (equal(tok, "__attribute__") || equal(tok, "__attribute")) {
            tok = attribute_list(tok->next, attr);
            continue;
        }
        if ((equal(tok, "asm") || equal(tok, "__asm__") || equal(tok, "__asm")) && equal(tok->next, "(")) {
            tok = skip(tok->next, "(");
            if (tok->kind != TK_STR) error_tok(tok, "expected a string");
            attr->asm_label = tok->str;
            tok = skip(tok->next, ")");
            continue;
        }
        if (equal(tok, "[") && equal(tok->next, "[")) {
            // C23 [[attribute]]: only noreturn/maybe_unused etc., all ignorable
            int depth = 0;
            do {
                if (equal(tok, "[")) depth++;
                else if (equal(tok, "]")) depth--;
                tok = tok->next;
            } while (depth > 0);
            continue;
        }
        return tok;
    }
}

// The attributes of the declaration being parsed, so that attributes
// written inside declarators reach it.
VarAttr *decl_attr;

// --- declaration specifiers ---

bool is_typename(Token *tok) {
    static HashMap map;
    if (map.capacity == 0) {
        static char *kw[] = {
            "void", "_Bool", "char", "short", "int", "long", "struct", "union", "typedef",
            "enum", "static", "extern", "_Alignas", "signed", "unsigned", "const", "volatile",
            "auto", "register", "restrict", "__restrict", "__restrict__", "_Noreturn", "float",
            "double", "typeof", "inline", "_Thread_local", "__thread", "_Atomic", "__typeof",
            "__typeof__", "__inline", "__inline__", "__signed__", "__signed", "__volatile__",
            "__volatile", "__const", "__const__", "__extension__", "__attribute__", "__attribute",
            "bool", "__int128", "_Float64", "__builtin_va_list", "_Complex", "__label__",
        };
        for (size_t i = 0; i < sizeof(kw) / sizeof(*kw); i++) hashmap_put(&map, kw[i], (void *)1);
    }
    if (hashmap_get2(&map, tok->loc, tok->len)) {
        if (equal(tok, "bool") && !cplusplus && !is_keyword(tok) && !find_typedef(tok)) return false;
        return true;
    }
    if (cplusplus) {
        if (tok->kind == TK_STR || tok->kind == TK_NUM) return false;
        if (tok->kind == TK_IDENT && equal(tok->next, "::")) return cxx_is_type_start(tok);
        if (find_typedef(tok)) return true;
        return cxx_is_type_start(tok);
    }
    return find_typedef(tok) != NULL;
}

static Type *struct_decl(Token **rest, Token *tok);
static Type *union_decl(Token **rest, Token *tok);
static Type *enum_specifier(Token **rest, Token *tok);
static Type *typeof_specifier(Token **rest, Token *tok);

Type *declspec(Token **rest, Token *tok, VarAttr *attr) {
    enum {
        VOID = 1 << 0, BOOL = 1 << 2, CHAR = 1 << 4, SHORT = 1 << 6, INT = 1 << 8,
        LONG = 1 << 10, FLOAT = 1 << 12, DOUBLE = 1 << 14, OTHER = 1 << 16,
        SIGNED = 1 << 17, UNSIGNED = 1 << 18,
    };
    Type *ty = ty_int;
    int counter = 0;
    bool is_const = false;

    while (is_typename(tok)) {
        if (equal(tok, "__attribute__") || equal(tok, "__attribute")) {
            tok = attributes(tok, attr);
            continue;
        }
        if (cplusplus) {
            if (equal(tok, "virtual") || equal(tok, "explicit") || equal(tok, "friend") || equal(tok, "constexpr") ||
                equal(tok, "consteval") || equal(tok, "constinit") || equal(tok, "mutable") ||
                equal(tok, "thread_local") || equal(tok, "register")) {
                if (attr) {
                    if (equal(tok, "virtual")) attr->is_virtual = true;
                    else if (equal(tok, "explicit")) attr->is_explicit = true;
                    else if (equal(tok, "friend")) attr->is_friend = true;
                    else if (equal(tok, "constexpr") || equal(tok, "consteval")) attr->is_constexpr = true;
                    else if (equal(tok, "thread_local")) attr->is_tls = true;
                }
                tok = tok->next;
                continue;
            }
            if (equal(tok, "auto")) {
                if (counter) break;
                ty = ty_auto;
                counter += OTHER;
                tok = tok->next;
                continue;
            }
            if (equal(tok, "class") || equal(tok, "struct") || equal(tok, "union")) {
                if (counter) break;
                int kind = equal(tok, "class") ? 1 : equal(tok, "struct") ? 0 : 2;
                ty = cxx_class_specifier(&tok, tok->next, kind, attr);
                counter += OTHER;
                continue;
            }
            if (equal(tok, "enum")) {
                if (counter) break;
                ty = cxx_enum_specifier(&tok, tok->next);
                counter += OTHER;
                continue;
            }
            if (equal(tok, "typename") || equal(tok, "decltype") || equal(tok, "::") ||
                (tok->kind == TK_IDENT && (equal(tok->next, "::") || equal(tok->next, "<")))) {
                if (counter) break;
                Token *t2;
                Type *t = cxx_type_name(&t2, tok);
                if (!t) error_tok(tok, "unknown type name");
                ty = t;
                tok = t2;
                counter += OTHER;
                continue;
            }
        }
        // storage classes
        if (equal(tok, "typedef") || equal(tok, "static") || equal(tok, "extern") ||
            equal(tok, "inline") || equal(tok, "__inline") || equal(tok, "__inline__") ||
            equal(tok, "_Thread_local") || equal(tok, "__thread") || equal(tok, "_Noreturn")) {
            if (!attr) error_tok(tok, "storage class specifier is not allowed in this context");
            if (equal(tok, "typedef")) attr->is_typedef = true;
            else if (equal(tok, "static")) attr->is_static = true;
            else if (equal(tok, "extern")) attr->is_extern = true;
            else if (equal(tok, "_Noreturn")) attr->is_noreturn = true;
            else if (equal(tok, "_Thread_local") || equal(tok, "__thread")) attr->is_tls = true;
            else attr->is_inline = true;
            if (attr->is_typedef && (attr->is_static || attr->is_extern || attr->is_inline || attr->is_tls))
                error_tok(tok, "typedef may not be used together with static, extern, inline, __thread or _Thread_local");
            tok = tok->next;
            continue;
        }
        if (equal(tok, "const") || equal(tok, "__const") || equal(tok, "__const__")) {
            is_const = true;
            tok = tok->next;
            continue;
        }
        if (consume(&tok, tok, "volatile") || consume(&tok, tok, "__volatile__") ||
            consume(&tok, tok, "__volatile") || consume(&tok, tok, "auto") ||
            consume(&tok, tok, "register") || consume(&tok, tok, "restrict") ||
            consume(&tok, tok, "__restrict") || consume(&tok, tok, "__restrict__") ||
            consume(&tok, tok, "__extension__") || consume(&tok, tok, "_Complex"))
            continue;

        if (equal(tok, "_Atomic")) {
            tok = tok->next;
            if (equal(tok, "(")) {
                ty = typename(&tok, tok->next);
                tok = skip(tok, ")");
                counter += OTHER;
            }
            continue;
        }

        if (equal(tok, "_Alignas")) {
            if (!attr) error_tok(tok, "_Alignas is not allowed in this context");
            tok = skip(tok->next, "(");
            if (is_typename(tok)) attr->align = typename(&tok, tok)->align;
            else attr->align = (int)const_expr(&tok, tok);
            tok = skip(tok, ")");
            continue;
        }

        // user-defined types
        Type *ty2 = find_typedef(tok);
        if (equal(tok, "struct") || equal(tok, "union") || equal(tok, "enum") || equal(tok, "typeof") ||
            equal(tok, "__typeof") || equal(tok, "__typeof__") || equal(tok, "__builtin_va_list") || ty2) {
            if (counter) break;
            if (equal(tok, "struct")) ty = struct_decl(&tok, tok->next);
            else if (equal(tok, "union")) ty = union_decl(&tok, tok->next);
            else if (equal(tok, "enum")) ty = enum_specifier(&tok, tok->next);
            else if (equal(tok, "__builtin_va_list")) {
                ty = va_list_type();
                tok = tok->next;
            } else if (ty2 && !equal(tok, "typeof") && !equal(tok, "__typeof") && !equal(tok, "__typeof__")) {
                ty = ty2;
                tok = tok->next;
            } else {
                ty = typeof_specifier(&tok, tok->next);
            }
            counter += OTHER;
            continue;
        }

        // built-in types
        if (equal(tok, "void")) counter += VOID;
        else if (equal(tok, "_Bool") || equal(tok, "bool")) counter += BOOL;
        else if (equal(tok, "char")) counter += CHAR;
        else if (equal(tok, "short")) counter += SHORT;
        else if (equal(tok, "int")) counter += INT;
        else if (equal(tok, "long")) counter += LONG;
        else if (equal(tok, "__int128")) counter += LONG * 2; // not really 128-bit
        else if (equal(tok, "float")) counter += FLOAT;
        else if (equal(tok, "double") || equal(tok, "_Float64")) counter += DOUBLE;
        else if (equal(tok, "signed") || equal(tok, "__signed__") || equal(tok, "__signed")) counter |= SIGNED;
        else if (equal(tok, "unsigned")) counter |= UNSIGNED;
        else if (equal(tok, "__label__")) {
            // local label declarations: labels are function-wide anyway
            while (!equal(tok, ";")) tok = tok->next;
            *rest = tok->next;
            return NULL;
        } else unreachable();

        switch (counter) {
        case VOID: ty = ty_void; break;
        case BOOL: ty = ty_bool; break;
        case CHAR: case SIGNED + CHAR: ty = ty_char; break;
        case UNSIGNED + CHAR: ty = ty_uchar; break;
        case SHORT: case SHORT + INT: case SIGNED + SHORT: case SIGNED + SHORT + INT: ty = ty_short; break;
        case UNSIGNED + SHORT: case UNSIGNED + SHORT + INT: ty = ty_ushort; break;
        case INT: case SIGNED: case SIGNED + INT: ty = ty_int; break;
        case UNSIGNED: case UNSIGNED + INT: ty = ty_uint; break;
        case LONG: case LONG + INT: case LONG + LONG: case LONG + LONG + INT: case SIGNED + LONG:
        case SIGNED + LONG + INT: case SIGNED + LONG + LONG: case SIGNED + LONG + LONG + INT:
            ty = ty_long; break;
        case UNSIGNED + LONG: case UNSIGNED + LONG + INT: case UNSIGNED + LONG + LONG:
        case UNSIGNED + LONG + LONG + INT:
            ty = ty_ulong; break;
        case FLOAT: ty = ty_float; break;
        case DOUBLE: ty = ty_double; break;
        case LONG + DOUBLE: ty = ty_ldouble; break;
        default: error_tok(tok, "invalid type");
        }
        tok = tok->next;
    }
    *rest = tok;
    if (is_const && ty->kind != TY_FUNC) ty = const_of(ty);
    return ty;
}

// func-params = ("void" | param ("," param)* ("," "...")?)? ")"
static Type *cxx_after_params(Token **rest, Token *tok, Type *ty);

static Type *func_params(Token **rest, Token *tok, Type *ty) {
    if (equal(tok, "void") && equal(tok->next, ")")) {
        Type *f = func_type(ty);
        if (cplusplus) return cxx_after_params(rest, tok->next->next, f);
        *rest = tok->next->next;
        return f;
    }
    Type head = {0};
    Type *cur = &head;
    bool is_variadic = false;
    bool no_proto = equal(tok, ")") && !cplusplus;
    Token *defaults[64];
    int nparams = 0;
    bool any_default = false;

    while (!equal(tok, ")")) {
        if (cur != &head) tok = skip(tok, ",");
        if (equal(tok, "...")) {
            is_variadic = true;
            tok = tok->next;
            skip(tok, ")");
            break;
        }
        Type *ty2;
        if (!cplusplus && tok->kind == TK_IDENT && !is_typename(tok) && (equal(tok->next, ",") || equal(tok->next, ")"))) {
            // K&R identifier list: the types come later, and default to int
            ty2 = copy_type(ty_int);
            ty2->name = tok;
            tok = tok->next;
        } else {
            VarAttr pattr = {0};
            ty2 = declspec(&tok, tok, &pattr);
            ty2 = declarator(&tok, tok, ty2);
        }
        Token *name = ty2->name;
        if (ty2->kind == TY_ARRAY) {
            ty2 = pointer_to(ty2->base);
            ty2->name = name;
        } else if (ty2->kind == TY_VLA) {
            ty2 = pointer_to(ty2->base);
            ty2->name = name;
        } else if (ty2->kind == TY_FUNC) {
            ty2 = pointer_to(ty2);
            ty2->name = name;
        }
        cur = cur->next = copy_type(ty2);
        Token *def = NULL;
        if (cplusplus && equal(tok, "=")) {
            def = tok->next;
            any_default = true;
            int depth = 0;
            for (tok = tok->next; tok->kind != TK_EOF; tok = tok->next) {
                if (equal(tok, "(") || equal(tok, "[") || equal(tok, "{")) depth++;
                else if (equal(tok, ")") || equal(tok, "]") || equal(tok, "}")) {
                    if (depth == 0) break;
                    depth--;
                } else if (depth == 0 && equal(tok, ",")) break;
            }
        }
        if (cplusplus && equal(tok, "...") && equal(tok->next, ")")) {
            is_variadic = true;
            tok = tok->next;
        }
        if (nparams < 64) defaults[nparams] = def;
        nparams++;
    }
    if (cur == &head) is_variadic = is_variadic || no_proto;

    ty = func_type(ty);
    ty->params = head.next;
    ty->is_variadic = is_variadic;
    ty->no_proto = no_proto;
    if (any_default) {
        ty->default_args = xcalloc(nparams + 1, sizeof(Node *));
        for (int i = 0; i < nparams && i < 64; i++)
            if (defaults[i]) {
                Node *n = new_node(ND_NULL_EXPR, defaults[i]);
                ty->default_args[i] = n;
            }
    }
    if (cplusplus) return cxx_after_params(rest, tok->next, ty);
    *rest = tok->next;
    return ty;
}

Type *cxx_func_params(Token **rest, Token *tok, Type *ret) { return func_params(rest, tok, ret); }

// After a C++ parameter list: cv- and ref-qualifiers, noexcept, virt-specifiers, a trailing return type.
static Type *cxx_after_params(Token **rest, Token *tok, Type *ty) {
    for (;;) {
        if (equal(tok, "const")) {
            ty->fn_const = true;
            tok = tok->next;
        } else if (equal(tok, "volatile") || equal(tok, "&") || equal(tok, "&&") || equal(tok, "override") ||
                   equal(tok, "final")) {
            tok = tok->next;
        } else if (equal(tok, "noexcept") || equal(tok, "throw")) {
            tok = tok->next;
            if (equal(tok, "(")) tok = skip_balanced(tok);
        } else if (equal(tok, "->")) {
            Type *rt = typename(&tok, tok->next);
            ty->return_ty = rt;
        } else if (equal(tok, "requires")) {
            tok = tok->next;
            while (!equal(tok, "{") && !equal(tok, ";") && !equal(tok, "=")) tok = tok->next;
        } else if (equal(tok, "__attribute__")) {
            tok = attributes(tok, decl_attr);
        } else {
            break;
        }
    }
    *rest = tok;
    return ty;
}

static Type *type_suffix(Token **rest, Token *tok, Type *ty);

// array-dimensions = ("static" | "restrict")* const-expr? "]" type-suffix
static Type *array_dimensions(Token **rest, Token *tok, Type *ty) {
    while (equal(tok, "static") || equal(tok, "restrict") || equal(tok, "const") ||
           equal(tok, "__restrict") || equal(tok, "volatile"))
        tok = tok->next;
    if (equal(tok, "]")) {
        ty = type_suffix(rest, tok->next, ty);
        return array_of(ty, -1);
    }
    Node *e = expr(&tok, tok);
    tok = skip(tok, "]");
    ty = type_suffix(rest, tok, ty);
    if (ty->kind == TY_VLA || !is_const_expr(e)) return vla_of(ty, e);
    return array_of(ty, (int)eval(e));
}

// In C++, `T x(args)` initializes x: the parentheses hold expressions, not parameters.
static bool cxx_paren_is_params(Token *tok) {
    Token *n = tok->next;
    if (equal(n, ")") || equal(n, "...") || equal(n, "[")) return true;
    if (n->kind == TK_NUM || n->kind == TK_STR) return false;
    if (deducing) return true;
    return is_typename(n);
}

static Type *type_suffix(Token **rest, Token *tok, Type *ty) {
    if (equal(tok, "(") && cplusplus && !cxx_paren_is_params(tok)) {
        *rest = tok;
        return ty;
    }
    if (equal(tok, "(")) return func_params(rest, tok->next, ty);
    if (equal(tok, "[")) return array_dimensions(rest, tok->next, ty);
    *rest = tok;
    return ty;
}

// pointers = ("*" ("const" | "volatile" | "restrict" | attribute)*)*
static Type *pointers(Token **rest, Token *tok, Type *ty) {
    for (;;) {
        if (cplusplus && (equal(tok, "&") || equal(tok, "&&"))) {
            bool rv = equal(tok, "&&");
            if (ty->kind == TY_REF) rv = rv && ty->is_rvref;
            else ty = ref_to(ty, rv);
            if (ty->kind == TY_REF) ty->is_rvref = rv;
            tok = tok->next;
            tok = attributes(tok, decl_attr);
            continue;
        }
        if (cplusplus && tok->kind == TK_IDENT && equal(tok->next, "::") && equal(tok->next->next, "*")) {
            // a pointer to member: kept as a plain pointer
            tok = tok->next->next;
        }
        if (!consume(&tok, tok, "*")) break;
        ty = pointer_to(ty);
        for (;;) {
            if (equal(tok, "const") || equal(tok, "__const")) {
                ty = const_of(ty);
                tok = tok->next;
            } else if (equal(tok, "volatile") || equal(tok, "restrict") || equal(tok, "__restrict") ||
                       equal(tok, "__restrict__") || equal(tok, "__volatile__") || equal(tok, "_Nonnull") ||
                       equal(tok, "_Nullable") || equal(tok, "_Atomic")) {
                tok = tok->next;
            } else if (equal(tok, "__attribute__")) {
                tok = attributes(tok, decl_attr);
            } else {
                break;
            }
        }
    }
    *rest = tok;
    return ty;
}

// declarator = pointers ("(" ident ")" | "(" declarator ")" | ident) type-suffix
Type *declarator(Token **rest, Token *tok, Type *ty) {
    ty = pointers(&tok, tok, ty);
    tok = attributes(tok, decl_attr);

    if (equal(tok, "(") && !is_typename(tok->next) && !equal(tok->next, ")")) {
        Token *start = tok;
        Type dummy = {0};
        declarator(&tok, start->next, &dummy);
        tok = skip(tok, ")");
        ty = type_suffix(rest, tok, ty);
        return declarator(&tok, start->next, ty);
    }

    Token *name = NULL;
    Token *name_pos = tok;
    Scope *qual = NULL;
    if (cplusplus) {
        if (equal(tok, "...")) tok = tok->next; // a parameter pack
        if (tok->kind == TK_IDENT || equal(tok, "::")) {
            Token *t = tok;
            Scope *q = cxx_qualifier(&t, tok);
            if (q && (t->kind == TK_IDENT || equal(t, "operator") || equal(t, "~"))) {
                qual = q;
                tok = t;
            }
        }
        if (equal(tok, "operator")) {
            name = cxx_operator_name(&tok, tok);
        } else if (equal(tok, "~") && tok->next->kind == TK_IDENT) {
            name = synth_ident(format("~%.*s", tok->next->len, tok->next->loc), tok->next);
            tok = tok->next->next;
        }
    }
    if (!name && tok->kind == TK_IDENT) {
        name = tok;
        tok = tok->next;
    }
    ty = type_suffix(&tok, tok, ty);
    if (qual) {
        if (ty->kind == TY_FUNC || ty->kind == TY_ARRAY || 1) {
            ty = copy_type(ty);
            ty->qual = qual;
        }
    }
    tok = attributes(tok, decl_attr);
    if (decl_attr && decl_attr->asm_label && ty->kind == TY_FUNC) ty->asm_label = decl_attr->asm_label;
    ty->name = name;
    ty->name_pos = name_pos;
    *rest = tok;
    return ty;
}

// abstract-declarator = pointers ("(" abstract-declarator ")")? type-suffix
Type *abstract_declarator(Token **rest, Token *tok, Type *ty) {
    ty = pointers(&tok, tok, ty);
    if (equal(tok, "(") && !is_typename(tok->next) && !equal(tok->next, ")")) {
        Token *start = tok;
        Type dummy = {0};
        abstract_declarator(&tok, start->next, &dummy);
        tok = skip(tok, ")");
        ty = type_suffix(rest, tok, ty);
        return abstract_declarator(&tok, start->next, ty);
    }
    return type_suffix(rest, tok, ty);
}

// type-name = declspec abstract-declarator
Type *typename(Token **rest, Token *tok) {
    Type *ty = declspec(&tok, tok, NULL);
    return abstract_declarator(rest, tok, ty);
}

static bool is_end(Token *tok) { return equal(tok, "}") || (equal(tok, ",") && equal(tok->next, "}")); }

// enum-specifier = ident? "{" enum-list? "}" | ident
static Type *enum_specifier(Token **rest, Token *tok) {
    Type *ty = enum_type();
    tok = attributes(tok, NULL);
    Token *tag = NULL;
    if (tok->kind == TK_IDENT) {
        tag = tok;
        tok = tok->next;
    }
    if (equal(tok, ":")) {
        // C23 fixed underlying type
        Type *base = typename(&tok, tok->next);
        ty->size = base->size;
        ty->align = base->align;
        ty->is_unsigned = base->is_unsigned;
    }
    if (tag && !equal(tok, "{")) {
        Type *ty2 = find_tag(tag);
        if (!ty2) {
            push_tag_scope(tag, ty);
            *rest = tok;
            return ty;
        }
        if (ty2->kind != TY_ENUM) error_tok(tag, "not an enum tag");
        *rest = tok;
        return ty2;
    }
    tok = skip(tok, "{");

    int i = 0;
    int64_t val = 0;
    bool need_long = false, any_neg = false;
    while (!is_end(tok)) {
        if (i++ > 0) tok = skip(tok, ",");
        char *name = get_ident(tok);
        tok = attributes(tok->next, NULL);
        if (equal(tok, "=")) val = const_expr(&tok, tok->next);
        VarScope *sc = push_scope(name);
        sc->enum_ty = ty;
        sc->enum_val = val;
        if (val < 0) any_neg = true;
        if (val > 0xffffffffLL || val < -0x80000000LL) need_long = true;
        val++;
    }
    if (need_long) {
        ty->size = ty->align = 8;
    }
    ty->is_unsigned = !any_neg;
    *rest = attributes(skip(consume(&tok, tok, ",") ? tok : tok, "}"), NULL);
    if (tag) push_tag_scope(tag, ty);
    return ty;
}

// typeof-specifier = "(" (expr | typename) ")"
static Type *typeof_specifier(Token **rest, Token *tok) {
    tok = skip(tok, "(");
    Type *ty;
    if (is_typename(tok)) {
        ty = typename(&tok, tok);
    } else {
        Node *node = expr(&tok, tok);
        add_type(node);
        ty = node->ty;
    }
    *rest = skip(tok, ")");
    return ty;
}

// struct-members = (declspec declarator ("," declarator)* ";")*
static void struct_members(Token **rest, Token *tok, Type *ty) {
    Member head = {0};
    Member *cur = &head;
    int idx = 0;

    while (!equal(tok, "}")) {
        if (equal(tok, "_Static_assert") || equal(tok, "static_assert")) {
            tok = static_assertion(tok);
            continue;
        }
        if (consume(&tok, tok, ";")) continue;
        VarAttr attr = {0};
        Type *basety = declspec(&tok, tok, &attr);
        bool first = true;

        // anonymous struct or union member
        if ((basety->kind == TY_STRUCT || basety->kind == TY_UNION) && consume(&tok, tok, ";")) {
            Member *mem = xcalloc(1, sizeof(Member));
            mem->ty = basety;
            mem->idx = idx++;
            mem->align = attr.align ? attr.align : mem->ty->align;
            cur = cur->next = mem;
            continue;
        }

        while (!consume(&tok, tok, ";")) {
            if (!first) tok = skip(tok, ",");
            first = false;
            Member *mem = xcalloc(1, sizeof(Member));
            VarAttr *saved = decl_attr;
            decl_attr = &attr;
            mem->ty = declarator(&tok, tok, basety);
            mem->name = mem->ty->name;
            mem->idx = idx++;
            if (consume(&tok, tok, ":")) {
                mem->is_bitfield = true;
                mem->bit_width = (int)const_expr(&tok, tok);
            }
            tok = attributes(tok, &attr);
            decl_attr = saved;
            mem->align = attr.align ? attr.align : mem->ty->align;
            if (attr.is_packed) mem->align = 1;
            cur = cur->next = mem;
        }
    }

    // a flexible array member
    if (cur != &head && cur->ty->kind == TY_ARRAY && cur->ty->array_len < 0) {
        cur->ty = array_of(cur->ty->base, 0);
        ty->is_flexible = true;
    }
    *rest = tok->next;
    ty->members = head.next;
}

int align_down(int n, int align) { return align_to(n - align + 1, align); }

void layout_struct(Type *ty) {
    int bits = 0;
    for (Member *mem = ty->members; mem; mem = mem->next) {
        if (mem->is_bitfield && mem->bit_width == 0) {
            // a zero-width bit-field aligns the next field to its type
            bits = align_to(bits, mem->ty->size * 8);
        } else if (mem->is_bitfield) {
            int sz = mem->ty->size;
            if (bits / (sz * 8) != (bits + mem->bit_width - 1) / (sz * 8)) bits = align_to(bits, sz * 8);
            mem->offset = align_down(bits / 8, sz);
            mem->bit_offset = bits % (sz * 8);
            bits += mem->bit_width;
        } else {
            if (!ty->is_packed) bits = align_to(bits, mem->align * 8);
            mem->offset = bits / 8;
            bits += mem->ty->size * 8;
        }
        if (!ty->is_packed && !mem->is_bitfield && ty->align < mem->align) ty->align = mem->align;
        if (mem->is_bitfield && !ty->is_packed && ty->align < mem->ty->align) ty->align = mem->ty->align;
    }
    ty->size = align_to(bits, ty->align * 8) / 8;
}

void layout_union(Type *ty) {
    for (Member *mem = ty->members; mem; mem = mem->next) {
        if (ty->align < mem->align) ty->align = mem->align;
        int sz = mem->is_bitfield ? (mem->bit_width + 7) / 8 : mem->ty->size;
        if (ty->size < sz) ty->size = sz;
    }
    ty->size = align_to(ty->size, ty->align);
}

// struct-union-decl = attribute? ident? ("{" struct-members)?
static Type *struct_union_decl(Token **rest, Token *tok) {
    Type *ty = struct_type();
    VarAttr attr = {0};
    tok = attributes(tok, &attr);

    Token *tag = NULL;
    if (tok->kind == TK_IDENT) {
        tag = tok;
        tok = tok->next;
    }
    if (tag && !equal(tok, "{")) {
        *rest = tok;
        Type *ty2 = find_tag(tag);
        if (ty2) return ty2;
        ty->size = -1;
        push_tag_scope(tag, ty);
        return ty;
    }
    tok = skip(tok, "{");

    struct_members(&tok, tok, ty);
    tok = attributes(tok, &attr);
    ty->is_packed = attr.is_packed;
    if (attr.is_packed)
        for (Member *m = ty->members; m; m = m->next) m->align = 1;
    if (attr.align > ty->align) ty->align = attr.align;
    *rest = tok;

    if (tag) {
        // complete an earlier incomplete declaration in this scope
        Type *ty2 = hashmap_get2(&scope->tags, tag->loc, tag->len);
        if (ty2) {
            *ty2 = *ty;
            return ty2;
        }
        push_tag_scope(tag, ty);
    }
    return ty;
}

static Type *struct_decl(Token **rest, Token *tok) {
    Type *ty = struct_union_decl(rest, tok);
    ty->kind = TY_STRUCT;
    if (ty->size < 0) return ty;
    int align = ty->align;
    ty->align = 1;
    layout_struct(ty);
    if (align > ty->align) {
        ty->align = align;
        ty->size = align_to(ty->size, align);
    }
    return ty;
}

static Type *union_decl(Token **rest, Token *tok) {
    Type *ty = struct_union_decl(rest, tok);
    ty->kind = TY_UNION;
    if (ty->size < 0) return ty;
    int align = ty->align;
    ty->align = 1;
    ty->size = 0;
    layout_union(ty);
    if (align > ty->align) {
        ty->align = align;
        ty->size = align_to(ty->size, align);
    }
    return ty;
}

void declare_typedef(Token *name, Type *ty) {
    if (!name) error_tok(ty->name_pos, "typedef name omitted");
    push_scope(get_ident(name))->type_def = ty;
}

void parse_typedef(Token **rest, Token *tok, Type *basety) {
    bool first = true;
    while (!consume(&tok, tok, ";")) {
        if (!first) tok = skip(tok, ",");
        first = false;
        Type *ty = declarator(&tok, tok, basety);
        tok = attributes(tok, NULL);
        declare_typedef(ty->name, ty);
    }
    *rest = tok;
}

// The va_list of the SysV x86-64 ABI: struct { unsigned gp, fp; void *overflow, *reg_save; }[1]
Type *va_list_type(void) {
    static Type *ty;
    if (!ty) {
        Type *st = struct_type();
        st->kind = TY_STRUCT;
        Member *m[4];
        Type *tys[4] = {ty_uint, ty_uint, pointer_to(ty_void), pointer_to(ty_void)};
        for (int i = 0; i < 4; i++) {
            m[i] = xcalloc(1, sizeof(Member));
            m[i]->ty = tys[i];
            m[i]->align = tys[i]->align;
            m[i]->idx = i;
            if (i) m[i - 1]->next = m[i];
        }
        st->members = m[0];
        layout_struct(st);
        ty = array_of(st, 1);
    }
    return ty;
}

// static-assert = "_Static_assert" "(" const-expr ("," string)? ")" ";"
Token *static_assertion(Token *tok) {
    Token *start = tok;
    tok = skip(tok->next, "(");
    int64_t v = const_expr(&tok, tok);
    char *msg = "static assertion failed";
    if (consume(&tok, tok, ",")) {
        if (tok->kind == TK_STR) msg = format("static assertion failed: %s", tok->str);
        tok = tok->next;
    }
    tok = skip(tok, ")");
    if (!v) error_tok(start, "%s", msg);
    return skip(tok, ";");
}

// --- functions and globals ---

static Obj *new_function(char *name, Type *ty, VarAttr *attr) {
    Obj *fn = new_global_obj(name, ty);
    fn->is_function = true;
    fn->is_definition = false;
    fn->is_static = attr->is_static;
    fn->is_inline = attr->is_inline;
    if (attr->is_inline && attr->is_extern) fn->is_inline_extern = true;
    push_scope(name)->var = fn;
    hashmap_put(&functions, name, fn);
    return fn;
}

// The function a call to an undeclared name refers to (C89 implicit int).
Obj *implicit_function(Token *tok) {
    char *name = get_ident(tok);
    Obj *fn = find_func(name);
    if (fn) return fn;
    warn_tok(tok, "implicit declaration of function '%s'", name);
    Type *ty = func_type(ty_int);
    ty->is_variadic = true;
    ty->no_proto = true;
    VarAttr attr = {0};
    Scope *saved = scope;
    scope = file_scope;
    fn = new_function(name, ty, &attr);
    scope = saved;
    return fn;
}

Obj *declare_function(Type *ty, VarAttr *attr, Token *tok) {
    if (!ty->name) error_tok(ty->name_pos, "function name omitted");
    char *name = get_ident(ty->name);
    Obj *fn = find_func(name);
    if (fn) {
        if (!fn->is_function) error_tok(ty->name, "redeclared as a different kind of symbol");
        if (attr->is_static) fn->is_static = true;
        if (attr->is_inline) fn->is_inline = true;
        else if (!attr->is_static && !fn->is_static) fn->is_inline_extern = true; // a plain declaration makes an inline definition external
        if (attr->is_extern && attr->is_inline) fn->is_inline_extern = true;
        if (!ty->no_proto || fn->ty->no_proto) {
            Type *nt = copy_type(ty);
            if (!nt->asm_label) nt->asm_label = fn->ty->asm_label;
            fn->ty = nt;
        }
        // make the name visible in this scope too (a block-scope declaration)
        if (scope != file_scope) push_scope(name)->var = fn;
    } else {
        Scope *saved = scope;
        // functions always have file scope as far as linkage goes
        fn = new_function(name, ty, attr);
        scope = saved;
        if (scope != file_scope) {
            VarScope *vs = hashmap_get(&file_scope->vars, name);
            if (!vs) hashmap_put(&file_scope->vars, name, hashmap_get(&scope->vars, name));
        }
    }
    if (attr->is_weak) fn->is_weak = true;
    if (attr->is_ctor) fn->is_ctor_attr = true;
    if (attr->is_used) fn->is_used_attr = true;
    if (attr->alias) {
        fn->alias_of = attr->alias;
        fn->is_definition = true;
    }
    if (fn->ty->asm_label) fn->asm_name = fn->ty->asm_label;
    else if (attr->asm_label) fn->asm_name = attr->asm_label;
    (void)tok;
    return fn;
}

Token *function(Token *tok, Type *basety, VarAttr *attr) {
    VarAttr *saved = decl_attr;
    decl_attr = attr;
    Type *ty = declarator(&tok, tok, basety);
    tok = attributes(tok, attr);
    decl_attr = saved;
    Obj *fn = declare_function(ty, attr, tok);

    // K&R parameter declarations: `int f(a, b) int a; char *b; { ... }`
    if (!equal(tok, "{") && !equal(tok, ";") && !equal(tok, ",") && is_typename(tok)) {
        while (!equal(tok, "{")) {
            VarAttr pa = {0};
            Type *bt = declspec(&tok, tok, &pa);
            bool first = true;
            while (!consume(&tok, tok, ";")) {
                if (!first) tok = skip(tok, ",");
                first = false;
                Type *pt = declarator(&tok, tok, bt);
                if (pt->kind == TY_ARRAY) {
                    Token *n = pt->name;
                    pt = pointer_to(pt->base);
                    pt->name = n;
                }
                for (Type *p = fn->ty->params; p; p = p->next)
                    if (p->name && pt->name && p->name->len == pt->name->len &&
                        !memcmp(p->name->loc, pt->name->loc, p->name->len)) {
                        Type *nx = p->next;
                        Token *nm = p->name;
                        *p = *copy_type(pt);
                        p->next = nx;
                        p->name = nm;
                    }
            }
        }
        fn->ty->no_proto = false;
        fn->ty->is_variadic = false;
    }

    if (consume(&tok, tok, ";")) return tok;
    if (equal(tok, ",")) {
        // more declarators after a function declaration: `int f(void), g(int);`
        while (consume(&tok, tok, ",")) {
            VarAttr a2 = *attr;
            decl_attr = &a2;
            Type *t2 = declarator(&tok, tok, basety);
            tok = attributes(tok, &a2);
            decl_attr = saved;
            if (t2->kind == TY_FUNC) declare_function(t2, &a2, tok);
            else error_tok(tok, "mixed function and variable declarators are not supported");
        }
        return skip(tok, ";");
    }
    if (fn->is_definition) error_tok(ty->name, "redefinition of '%s'", fn->name);
    fn->is_definition = true;
    fn->ty = ty;
    if (!fn->ty->asm_label && fn->asm_name != fn->name) fn->ty->asm_label = fn->asm_name;
    fn->is_root = !fn->is_inline || fn->is_inline_extern || fn->is_used_attr || fn->is_ctor_attr;
    if (attr->is_static && attr->is_inline) fn->is_root = fn->is_used_attr || fn->is_ctor_attr;
    parse_function_body(fn, tok, &tok);
    return tok;
}

// A global variable declaration (after the declspec), up to and including ';'.
Token *global_variable(Token *tok, Type *basety, VarAttr *attr) {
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
            declare_function(ty, &a, tok);
            continue;
        }
        char *name = get_ident(ty->name);

        Obj *var = NULL;
        VarScope *vs = hashmap_get(&file_scope->vars, name);
        if (vs && vs->var && !vs->var->is_function && !vs->var->is_local) var = vs->var;

        if (var) {
            // a redeclaration: complete the type, and merge the definition
            if (var->ty->kind == TY_ARRAY && var->ty->array_len < 0 && ty->kind == TY_ARRAY && ty->array_len >= 0)
                var->ty = ty;
            if (a.is_static) var->is_static = true;
            if (!a.is_extern) {
                if (var->is_tentative || !var->is_definition) {
                    var->is_definition = true;
                    var->is_tentative = !equal(tok, "=");
                    if (!equal(tok, "=")) var->ty = ty->kind == TY_ARRAY && ty->array_len < 0 ? var->ty : ty;
                }
            }
        } else {
            var = new_gvar(name, ty);
            var->is_definition = !a.is_extern;
            var->is_static = a.is_static;
            var->is_tls = a.is_tls;
            var->is_tentative = !a.is_extern && !equal(tok, "=");
            if (a.align) var->align = a.align;
            if (a.asm_label) var->asm_name = a.asm_label;
            if (a.alias) {
                var->alias_of = a.alias;
                var->is_definition = true;
                var->is_tentative = false;
            }
        }
        if (scope != file_scope) push_scope(name)->var = var;
        if (a.is_weak) var->is_weak = true;
        if (a.is_used) var->is_used_attr = true;

        if (equal(tok, "=")) {
            if (a.is_extern && !vs) var->is_definition = true;
            var->is_definition = true;
            var->is_tentative = false;
            gvar_initializer(&tok, tok->next, var);
        }
    }
    return tok;
}

// Is the declaration that starts here a function (it has a parameter list right after the name)?
bool is_function(Token *tok) {
    if (equal(tok, ";")) return false;
    Type dummy = {0};
    VarAttr a = {0};
    VarAttr *saved = decl_attr;
    decl_attr = &a;
    Type *ty = declarator(&tok, tok, &dummy);
    decl_attr = saved;
    return ty->kind == TY_FUNC;
}

// Drop the inline and static functions nothing uses.
static Obj *func_by_asm(char *name) { return hashmap_get(&by_asm, name); }

static void mark_live(void) {
    by_asm = (HashMap){0};
    for (Obj *v = globals; v; v = v->next)
        if (v->is_function) {
            v->is_live = false;
            Obj *old = hashmap_get(&by_asm, v->asm_name);
            if (!old || (!old->is_definition && v->is_definition)) hashmap_put(&by_asm, v->asm_name, v);
        }
    Obj **work = NULL;
    int n = 0, cap = 0;
#define PUSH(f)                                                                          \
    do {                                                                                 \
        if ((f) && (f)->is_function && !(f)->is_live) {                                  \
            (f)->is_live = true;                                                         \
            if (n == cap) work = realloc(work, sizeof(Obj *) * (cap = cap ? cap * 2 : 64)); \
            work[n++] = (f);                                                             \
        }                                                                                \
    } while (0)
    for (Obj *v = globals; v; v = v->next)
        if (v->is_function && v->is_definition && v->is_root) PUSH(v);
    for (Obj *v = globals; v; v = v->next)
        for (Relocation *r = v->rel; r; r = r->next) {
            Obj *f = func_by_asm(*r->label);
            PUSH(f);
        }
    for (int i = 0; i < global_refs.len; i++) {
        Obj *f = func_by_asm(global_refs.data[i]);
        PUSH(f);
    }
    while (n > 0) {
        Obj *f = work[--n];
        // every function with this symbol is the same function
        Obj *g0 = func_by_asm(f->asm_name);
        PUSH(g0);
        for (int i = 0; i < f->refs.len; i++) {
            Obj *g = func_by_asm(f->refs.data[i]);
            PUSH(g);
        }
        if (f->alias_of) {
            Obj *g = func_by_asm(f->alias_of);
            PUSH(g);
        }
    }
#undef PUSH
    free(work);
    // declarations share liveness with their definition
    for (Obj *v = globals; v; v = v->next)
        if (v->is_function && !v->is_live) {
            Obj *d = func_by_asm(v->asm_name);
            if (d && d->is_live) v->is_live = true;
        }
}

void mark_live_all(void) { mark_live(); }

void add_toplevel_asm(char *s) { strarray_push(&toplevel_asm, s); }

Token *top_level_decl(Token *tok) {
    if (equal(tok, "_Static_assert") || equal(tok, "static_assert")) return static_assertion(tok);
    if ((equal(tok, "asm") || equal(tok, "__asm__") || equal(tok, "__asm")) && equal(tok->next, "(")) {
        tok = skip(tok->next, "(");
        if (tok->kind != TK_STR) error_tok(tok, "expected a string");
        add_toplevel_asm(tok->str);
        tok = skip(tok->next, ")");
        return skip(tok, ";");
    }
    if (consume(&tok, tok, ";")) return tok;
    if (cplusplus) {
        extern Token *cxx_top_level(Token * tok);
        return cxx_top_level(tok);
    }

    VarAttr attr = {0};
    tok = attributes(tok, &attr);
    if (!is_typename(tok) && tok->kind == TK_IDENT) {
        // an old-style definition with an implicit int return type
        warn_tok(tok, "type defaults to 'int'");
        if (is_function(tok)) return function(tok, ty_int, &attr);
        return global_variable(tok, ty_int, &attr);
    }
    Type *basety = declspec(&tok, tok, &attr);
    if (!basety) return tok; // __label__

    if (attr.is_typedef) {
        parse_typedef(&tok, tok, basety);
        return tok;
    }
    if (is_function(tok)) return function(tok, basety, &attr);
    return global_variable(tok, basety, &attr);
}

Obj *parse(Token *tok) {
    file_scope = scope = new_scope(NULL, SC_NAMESPACE);
    file_scope->name = file_scope->qname = "";
    globals = last_global = NULL;
    functions = (HashMap){0};
    global_refs.len = 0;
    toplevel_asm.len = 0;

    if (cplusplus && !ty_auto) {
        ty_auto = copy_type(ty_void);
        ty_auto->origin = NULL;
    }
    while (tok->kind != TK_EOF) tok = top_level_decl(tok);
    if (cplusplus) {
        extern void cxx_finish(void);
        cxx_finish();
    }

    // a tentative definition of an incomplete array has one element
    for (Obj *v = globals; v; v = v->next)
        if (!v->is_function && v->ty->kind == TY_ARRAY && v->ty->array_len < 0 && v->is_definition) {
            if (v->is_tentative) v->ty = array_of(v->ty->base, 1);
            else if (!v->init_data) error_tok(v->ty->name ? v->ty->name : tok, "array size missing");
        }
    for (Obj *v = globals; v; v = v->next) {
        if (v->is_function || !v->is_tentative || !v->is_definition) continue;
        if (opt_fcommon && !v->is_static && !v->is_tls) v->is_common = true;
    }
    mark_live();
    return globals;
}
