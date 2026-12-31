// Declarations: resolving type names, declaring user classes and their
// members, and looking members up.
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include "gen.h"

Class *cur_class;
char *main_class;
static Decl *cur_decl;       // the declaration whose names are in scope
static StrVec *method_tparams;

// ---------------- names ----------------

static char *ns_slash(const char *ns) {
    char *s = xstrdup(ns);
    for (char *p = s; *p; p++)
        if (*p == '.') *p = '/';
    return s;
}

static char *decl_jvm_name(Decl *d) {
    if (d->outer) return fmt("%s$%s", decl_jvm_name(d->outer), d->name);
    if (!d->ns[0]) return xstrdup(d->name);
    return fmt("%s/%s", ns_slash(d->ns), d->name);
}

Class *jvm_class(const char *name) {
    return lookup_class_jvm(name);
}

// Library or user class in a namespace (slash form), with arity.
static Class *class_in_ns(const char *nss, const char *name, int nargs) {
    char *base = nss[0] ? fmt("%s/%s", nss, name) : xstrdup(name);
    Class *c;
    if (nargs) {
        c = lookup_class_jvm(fmt("%s$%d", base, nargs));
        // Func$2 is Func<,>; List$1 is an anonymous class inside List
        if (c && (c->decl || c->tparams.len == nargs)) return c;
    }
    c = lookup_class_jvm(base);
    if (c && nargs == 0 && c->tparams.len && !c->decl) {
        // List without arguments is not List<T>; but allow raw use of library classes
    }
    return c;
}

static const struct { const char *cs; int nargs; const char *jvm; } aliases[] = {
    {"Exception", 0, "java/lang/Throwable"},
    {"SystemException", 0, "java/lang/RuntimeException"},
    {"ApplicationException", 0, "java/lang/RuntimeException"},
    {"ArgumentException", 0, "java/lang/IllegalArgumentException"},
    {"InvalidOperationException", 0, "java/lang/IllegalStateException"},
    {"NotSupportedException", 0, "java/lang/UnsupportedOperationException"},
    {"DivideByZeroException", 0, "java/lang/ArithmeticException"},
    {"ArithmeticException", 0, "java/lang/ArithmeticException"},
    {"IndexOutOfRangeException", 0, "java/lang/IndexOutOfBoundsException"},
    {"NullReferenceException", 0, "java/lang/NullPointerException"},
    {"InvalidCastException", 0, "java/lang/ClassCastException"},
    {"StackOverflowException", 0, "java/lang/StackOverflowError"},
    {"OutOfMemoryException", 0, "java/lang/OutOfMemoryError"},
    {"IOException", 0, "java/io/IOException"},
    {"FileNotFoundException", 0, "java/io/FileNotFoundException"},
    {"IEnumerable", 1, "java/lang/Iterable"},
    {"IEnumerable", 0, "java/lang/Iterable"},
    {"IComparable", 1, "java/lang/Comparable"},
    {"IComparable", 0, "java/lang/Comparable"},
    {"IComparer", 1, "java/util/Comparator"},
    {"IEnumerator", 1, "java/util/Iterator"},
    {"Type", 0, "java/lang/Class"},
    {0, 0, 0}};

Class *alias_class(const char *csname, int nargs) {
    for (int i = 0; aliases[i].cs; i++)
        if (!strcmp(aliases[i].cs, csname) && aliases[i].nargs == nargs) return lookup_class_jvm(aliases[i].jvm);
    return NULL;
}

static Type *keyword_type(const char *s) {
    static const struct { const char *n; Type **t; } kw[] = {
        {"int", &ty_int}, {"bool", &ty_bool}, {"string", &ty_string}, {"object", &ty_object},
        {"void", &ty_void}, {"double", &ty_double}, {"char", &ty_char}, {"long", &ty_long},
        {"float", &ty_float}, {"byte", &ty_byte}, {"sbyte", &ty_sbyte}, {"short", &ty_short},
        {"ushort", &ty_ushort}, {"uint", &ty_uint}, {"ulong", &ty_ulong}, {"decimal", &ty_decimal},
        {"dynamic", &ty_object}, {"nint", &ty_long}, {"nuint", &ty_ulong}, {0, 0}};
    for (int i = 0; kw[i].n; i++)
        if (!strcmp(kw[i].n, s)) return *kw[i].t;
    return NULL;
}

// System.Int32 and friends are the keyword types.
static Type *system_struct(const char *s) {
    static const struct { const char *n; const char *k; } m[] = {
        {"Int32", "int"}, {"Int64", "long"}, {"Int16", "short"}, {"Byte", "byte"},
        {"SByte", "sbyte"}, {"UInt32", "uint"}, {"UInt64", "ulong"}, {"UInt16", "ushort"},
        {"Double", "double"}, {"Single", "float"}, {"Boolean", "bool"}, {"Char", "char"},
        {"Decimal", "decimal"}, {"String", "string"}, {"Object", "object"}, {0, 0}};
    for (int i = 0; m[i].n; i++)
        if (!strcmp(m[i].n, s)) return keyword_type(m[i].k);
    return NULL;
}

static Decl *find_nested(Decl *d, const char *name, int nargs) {
    for (; d; d = d->outer) {
        for (int i = 0; i < d->nested.len; i++)
            if (!strcmp(d->nested.data[i]->name, name) && d->nested.data[i]->tparams.len == nargs)
                return d->nested.data[i];
        for (int i = 0; i < d->nested.len; i++)
            if (!strcmp(d->nested.data[i]->name, name)) return d->nested.data[i];
        if (!strcmp(d->name, name) && !d->outer) return d;
    }
    return NULL;
}

static Class *nested_in_class(Class *c, const char *name) {
    for (; c; c = c->super && c->super->kind == T_CLASS ? c->super->cls : NULL) {
        Class *n = find_class(fmt("%s$%s", c->name, name));
        if (n) return n;
        if (!c->super || c->super->cls == c) break;
    }
    return NULL;
}

Class *lookup_type_name(const char *name, int nargs, Decl *scope, Usings *us) {
    Decl *d = find_nested(scope, name, nargs);
    if (d && d->cls) return d->cls;
    // nested in base classes
    for (Decl *s = scope; s; s = s->outer)
        if (s->cls) {
            Class *n = nested_in_class(s->cls, name);
            if (n) return n;
        }
    // the current namespace and its parents
    const char *ns = scope ? scope->ns : "";
    char *nss = ns_slash(ns);
    for (;;) {
        Class *c = find_class(nss[0] ? fmt("%s/%s", nss, name) : name);
        if (c && c->decl) return c;
        char *s = strrchr(nss, '/');
        if (!nss[0]) break;
        if (s) *s = 0;
        else nss[0] = 0;
    }
    if (us) {
        for (int i = 0; i < us->alias_names.len; i++)
            if (!strcmp(us->alias_names.data[i], name)) {
                Type *t = resolve_type(us->alias_types.data[i]);
                if (t->kind == T_CLASS) return t->cls;
            }
        // user classes in used namespaces first
        for (int i = 0; i < us->usings.len; i++) {
            Class *c = find_class(fmt("%s/%s", ns_slash(us->usings.data[i]), name));
            if (c && c->decl) return c;
        }
    }
    Class *a = alias_class(name, nargs);
    if (a) return a;
    if (us) {
        for (int i = us->usings.len - 1; i >= 0; i--) {
            Class *c = class_in_ns(ns_slash(us->usings.data[i]), name, nargs);
            if (c) return c;
        }
    }
    Class *c = class_in_ns("", name, nargs);
    if (c) return c;
    return NULL;
}

bool namespace_known(const char *ns) {
    char *s = ns_slash(ns);
    if (package_exists(s)) return true;
    for (int i = 0; i < all_decls.len; i++) {
        const char *dn = all_decls.data[i]->ns;
        size_t n = strlen(ns);
        if (!strncmp(dn, ns, n) && (dn[n] == 0 || dn[n] == '.')) return true;
    }
    return false;
}

static Usings *cur_usings(void) {
    return cur_decl ? cur_decl->usings : NULL;
}

static Member *method_member;
static Type *resolve_inner(TypeSyn *s, bool quiet);

// T with its `where T : X` constraint (only the first class or interface counts)
static Type *constrained(const char *name, StrVec *names, SynVec *types, Type *bound) {
    static int depth;
    Type *t = tvar(name, bound);
    if (!names || depth) return t;
    for (int i = 0; i < names->len; i++)
        if (!strcmp(names->data[i], name)) {
            depth++; // where T : IComparable<T>: the inner T has no constraint
            Type *b = resolve_inner(types->data[i], true);
            depth--;
            if (b && (b->kind == T_CLASS || b->kind == T_TVAR)) t->cbound = b;
            break;
        }
    return t;
}

static Type *tparam_type(const char *name) {
    if (ctx) {
        for (Ctx *c = ctx; c; c = c->outer)
            for (int i = 0; i < c->tparams.len; i++)
                if (!strcmp(c->tparams.data[i], name)) {
                    Member *mm = c->m ? c->m->decl : NULL;
                    return constrained(c->tparams.data[i], mm ? &mm->cons_names : NULL, mm ? &mm->cons_types : NULL, NULL);
                }
    }
    if (method_tparams)
        for (int i = 0; i < method_tparams->len; i++)
            if (!strcmp(method_tparams->data[i], name))
                return constrained(method_tparams->data[i], method_member ? &method_member->cons_names : NULL,
                                   method_member ? &method_member->cons_types : NULL, NULL);
    for (Decl *d = cur_decl; d; d = d->outer) {
        for (int i = 0; i < d->tparams.len; i++)
            if (!strcmp(d->tparams.data[i], name)) {
                Type *b = d->cls && d->cls->tbounds ? d->cls->tbounds[i] : NULL;
                return constrained(d->tparams.data[i], &d->cons_names, &d->cons_types, b);
            }
        if (d->kind != D_CLASS && d->kind != D_STRUCT && d->kind != D_INTERFACE && d->kind != D_RECORD) break;
    }
    return NULL;
}

static Type *resolve_inner(TypeSyn *s, bool quiet) {
    Type *t = NULL;
    if (s->tuple) {
        if (!quiet) error_at(s->line, "tuples are not supported");
        return ty_object;
    }
    if (!s->qual && !s->args.len) {
        t = keyword_type(s->name);
        if (!t) t = tparam_type(s->name);
    }
    if (!t) {
        TypeVec args = {0};
        for (int i = 0; i < s->args.len; i++) {
            Type *a = resolve_type_q(s->args.data[i], quiet);
            if (!a) return NULL;
            vpush(args, a);
        }
        Class *c = NULL;
        if (s->qual) {
            // namespace-qualified or nested
            char *q = s->qual->name;
            for (TypeSyn *x = s->qual->qual; x; x = x->qual) q = fmt("%s.%s", x->name, q);
            if (namespace_known(q) || !strcmp(q, "System")) {
                c = class_in_ns(ns_slash(q), s->name, args.len);
                if (!c && !strcmp(q, "System") && !args.len) {
                    Type *k = system_struct(s->name);
                    if (k) t = k;
                }
                if (!c) c = find_class(fmt("%s/%s", ns_slash(q), s->name));
                if (!c && !strcmp(q, "System")) c = alias_class(s->name, args.len);
                if (!c && !strncmp(q, "System", 6)) c = alias_class(s->name, args.len);
            }
            if (!c && !t) {
                Type *outer = resolve_type_q(s->qual, true);
                if (outer && outer->kind == T_CLASS) {
                    c = find_class(fmt("%s$%s", outer->cls->name, s->name));
                }
            }
        } else {
            if (!strcmp(s->name, "Nullable") && args.len == 1) return box_type(args.data[0]);
            c = lookup_type_name(s->name, args.len, cur_decl, cur_usings());
            if (!c && !args.len) t = system_struct(s->name);
        }
        if (!t) {
            if (!c) {
                if (!quiet) error_at(s->line, "the type or namespace name '%s' could not be found", s->name);
                return NULL;
            }
            load_members(c);
            if (args.len && c->tparams.len && args.len != c->tparams.len && !quiet)
                error_at(s->line, "'%s' takes %d type arguments", c->csname, c->tparams.len);
            t = class_type(c, args.data, args.len);
        }
    }
    if (s->nullable && is_prim(t)) t = box_type(t);
    if (s->rank > 1) {
        // T[,] (then any jagged [] around it)
        t = md_array_of(t, s->rank);
        for (int i = 1; i < s->arrays; i++) t = array_of(t);
    } else
        for (int i = 0; i < s->arrays; i++) t = array_of(t);
    return t;
}

Type *resolve_type_q(TypeSyn *s, bool quiet) {
    if (!s) return ty_object;
    return resolve_inner(s, quiet);
}

Type *resolve_type(TypeSyn *s) {
    Type *t = resolve_type_q(s, false);
    return t ? t : ty_error;
}

// ---------------- member lookup ----------------

static bool same_params(Method *a, Method *b) {
    if (a->nparams != b->nparams) return false;
    for (int i = 0; i < a->nparams; i++)
        if (strcmp(descriptor(erasure(a->params[i])), descriptor(erasure(b->params[i])))) return false;
    return true;
}

static void collect_in(Class *c, const char *name, bool st, bool inst, MethodVec *out, int depth) {
    if (!c || depth > 40) return;
    load_members(c);
    for (int i = 0; i < c->methods.len; i++) {
        Method *m = c->methods.data[i];
        if (strcmp(m->name, name) || m->is_ctor) continue;
        if (m->is_static ? !st : !inst) continue;
        bool hidden = false;
        for (int j = 0; j < out->len; j++)
            if (same_params(out->data[j], m) && !out->data[j]->is_static == !m->is_static) hidden = true;
        if (!hidden) vpush(*out, m);
    }
    if (c->super && c->super->kind == T_CLASS && c->super->cls != c) collect_in(c->super->cls, name, st, inst, out, depth + 1);
    else if (!c->super && c != ty_object->cls) collect_in(ty_object->cls, name, st, inst, out, depth + 1);
    for (int i = 0; i < c->ifaces.len; i++) collect_in(c->ifaces.data[i]->cls, name, st, inst, out, depth + 1);
}

void collect_methods(Type *t, const char *name, bool st, bool inst, MethodVec *out) {
    if (t->kind == T_TVAR) t = t->cbound ? t->cbound : t->bound ? t->bound : ty_object;
    if (t->kind == T_ARRAY) t = ty_object;
    if (t->kind != T_CLASS) return;
    collect_in(t->cls, name, st, inst, out, 0);
}

Method *find_method_exact(Class *c, const char *name, int nparams) {
    load_members(c);
    for (int i = 0; i < c->methods.len; i++)
        if (!strcmp(c->methods.data[i]->name, name) && c->methods.data[i]->nparams == nparams) return c->methods.data[i];
    return NULL;
}

Field *lookup_field(Type *t, const char *name, Type **view) {
    if (t->kind == T_TVAR) t = t->cbound ? t->cbound : t->bound ? t->bound : ty_object;
    if (t->kind != T_CLASS && t->kind != T_ENUM) return NULL;
    for (Class *c = t->cls; c;) {
        load_members(c);
        for (int i = 0; i < c->fields.len; i++)
            if (!strcmp(c->fields.data[i]->name, name)) {
                if (view) *view = t;
                return c->fields.data[i];
            }
        if (!c->super || c->super->kind != T_CLASS || c->super->cls == c) break;
        c = c->super->cls;
    }
    // interface constants
    for (int i = 0; i < t->cls->ifaces.len; i++) {
        Field *f = lookup_field(t->cls->ifaces.data[i], name, view);
        if (f) return f;
    }
    return NULL;
}

static Method *getter_named(Type *t, const char *n, int nparams) {
    MethodVec v = {0};
    collect_methods(t, n, true, true, &v);
    for (int i = 0; i < v.len; i++)
        if (v.data[i]->nparams == nparams) return v.data[i];
    return NULL;
}

Method *property_getter(Type *t, const char *name) {
    Method *m = getter_named(t, fmt("get_%s", name), 0);
    if (m) return m;
    Type *b = t->kind == T_TVAR ? (t->cbound ? t->cbound : t->bound ? t->bound : ty_object) : t;
    if (b->kind == T_CLASS && (b->cls->java || b->cls == ty_object->cls)) {
        m = getter_named(t, fmt("Get%s", name), 0);
        if (m && m->ret->kind != T_VOID) return m;
        m = getter_named(t, fmt("Is%s", name), 0);
        if (m && m->ret->kind == T_BOOL) return m;
    }
    return NULL;
}

Method *property_setter(Type *t, const char *name) {
    Method *m = getter_named(t, fmt("set_%s", name), 1);
    if (m) return m;
    Type *b = t->kind == T_TVAR ? (t->cbound ? t->cbound : t->bound ? t->bound : ty_object) : t;
    if (b->kind == T_CLASS && b->cls->java) return getter_named(t, fmt("Set%s", name), 1);
    return NULL;
}

Class *helper_class(Type *t) {
    const char *n = NULL;
    switch (t->kind) {
    case T_BOOL: n = "System/Boolean"; break;
    case T_CHAR: n = "System/Char"; break;
    case T_BYTE: case T_SBYTE: case T_SHORT: case T_USHORT: case T_INT: n = "System/Int32"; break;
    case T_UINT: n = "System/UInt32"; break;
    case T_LONG: n = "System/Int64"; break;
    case T_ULONG: n = "System/UInt64"; break;
    case T_FLOAT: n = "System/Single"; break;
    case T_DOUBLE: case T_DECIMAL: n = "System/Double"; break;
    case T_CLASS:
        if (is_string(t)) n = "System/StringExt";
        else if (t->cls == ty_object->cls) n = "System/ObjectExt";
        break;
    case T_ARRAY: n = "System/ArrayExt"; break;
    }
    if (t->kind == T_UINT && !lookup_class_jvm(n)) n = "System/Int32";
    return n ? lookup_class_jvm(n) : NULL;
}

// The single abstract method of a delegate or functional interface.
static Method *sam_in(Class *c, int depth) {
    if (!c || depth > 20) return NULL;
    load_members(c);
    if (c->invoke) return c->invoke;
    for (int i = 0; i < c->methods.len; i++) {
        Method *m = c->methods.data[i];
        if (!m->is_abstract || m->is_static) continue;
        // Object's methods redeclared in interfaces (Comparator.equals)
        if (!strcmp(m->jname, "equals") || !strcmp(m->jname, "hashCode") || !strcmp(m->jname, "toString")) continue;
        return m;
    }
    for (int i = 0; i < c->ifaces.len; i++) {
        Method *m = sam_in(c->ifaces.data[i]->cls, depth + 1);
        if (m) return m;
    }
    return NULL;
}

Method *sam_method(Class *c) {
    load_members(c);
    if (!(c->flags & C_INTERFACE)) return NULL;
    return sam_in(c, 0);
}

// ---------------- declaring user classes ----------------

static void declare_class_names(Decl *d) {
    char *jn = decl_jvm_name(d);
    if (find_class(jn)) {
        error_at(d->line, "the namespace already contains a definition for '%s'", d->name);
        jn = fmt("%s$dup%d", jn, d->line);
    }
    Class *c = new_class(jn);
    c->csname = d->name;
    c->decl = d;
    c->loaded = true;
    d->cls = c;
    for (int i = 0; i < d->tparams.len; i++) vpush(c->tparams, d->tparams.data[i]);
    switch (d->kind) {
    case D_INTERFACE: c->flags |= C_INTERFACE | C_ABSTRACT; break;
    case D_STRUCT: c->flags |= C_STRUCT | C_SEALED; break;
    case D_ENUM: c->flags |= C_ENUM | C_SEALED; break;
    case D_DELEGATE: c->flags |= C_DELEGATE | C_INTERFACE | C_ABSTRACT; break;
    case D_RECORD: c->flags |= C_RECORD; break;
    }
    if (d->mods & M_ABSTRACT) c->flags |= C_ABSTRACT;
    if (d->mods & M_STATIC) c->flags |= C_STATIC | C_ABSTRACT | C_SEALED;
    if (d->mods & M_SEALED) c->flags |= C_SEALED;
    if (d->outer) c->outer = d->outer->cls;
    for (int i = 0; i < d->nested.len; i++) declare_class_names(d->nested.data[i]);
}

static void declare_bases(Decl *d) {
    Class *c = d->cls;
    cur_decl = d;
    if (d->kind == D_ENUM) c->super = class_type(jvm_class("System/Enum"), NULL, 0);
    for (int i = 0; i < d->bases.len; i++) {
        Type *b = resolve_type(d->bases.data[i]);
        if (b->kind != T_CLASS) {
            if (d->kind == D_ENUM) continue; // enum E : byte
            error_at(d->line, "bad base type");
            continue;
        }
        if (d->kind == D_ENUM) continue;
        load_members(b->cls);
        if (!(b->cls->flags & C_INTERFACE) && i == 0 && d->kind != D_INTERFACE) {
            if (d->kind == D_STRUCT) error_at(d->line, "a struct cannot have a base class");
            c->super = b;
        } else vpush(c->ifaces, b);
    }
    if (!c->super) c->super = ty_object;
    for (int i = 0; i < d->nested.len; i++) declare_bases(d->nested.data[i]);
}

static Method *new_method(Class *c, const char *name, Type *ret) {
    Method *m = xcalloc(1, sizeof(Method));
    m->owner = c;
    m->name = (char *)name;
    m->jname = (char *)name;
    m->ret = ret;
    vpush(c->methods, m);
    return m;
}

static void set_params(Method *m, ParamVec *ps, int extra) {
    m->nparams = ps->len + extra;
    m->params = xcalloc(m->nparams + 1, sizeof(Type *));
    m->pmods = xcalloc(m->nparams + 1, sizeof(int));
    m->defaults = xcalloc(m->nparams + 1, sizeof(Node *));
    for (int i = 0; i < ps->len; i++) {
        Param *p = ps->data[i];
        Type *t = resolve_type(p->type);
        if (p->mod == 1 || p->mod == 2) {
            m->pmods[i] = p->mod;
            t = array_of(t);
        }
        if (p->mod == 3) {
            m->varargs = true;
            if (t->kind != T_ARRAY) error_at(p->type->line, "params parameter must be an array");
        }
        if (p->mod == 4) m->ext = true;
        m->params[i] = t;
        m->defaults[i] = p->def;
    }
}

static int64_t enum_eval(Node *e, Decl *d, int64_t *vals, int n, bool *ok) {
    switch (e->kind) {
    case E_INT: case E_LONG: case E_CHAR: return e->ival;
    case E_NAME:
        for (int i = 0; i < n; i++)
            if (!strcmp(d->members.data[i]->name, e->name)) return vals[i];
        break;
    case E_MEMBER:
        if (e->lhs->kind == E_NAME && !strcmp(e->lhs->name, d->name))
            for (int i = 0; i < n; i++)
                if (!strcmp(d->members.data[i]->name, e->name)) return vals[i];
        break;
    case E_UNARY: {
        int64_t v = enum_eval(e->lhs, d, vals, n, ok);
        return e->op == OP_NEG ? -v : e->op == OP_BITNOT ? ~v : v;
    }
    case E_CAST: return enum_eval(e->lhs, d, vals, n, ok);
    case E_BINARY: {
        int64_t a = enum_eval(e->lhs, d, vals, n, ok), b = enum_eval(e->rhs, d, vals, n, ok);
        switch (e->op) {
        case OP_OR: return a | b;
        case OP_AND: return a & b;
        case OP_XOR: return a ^ b;
        case OP_ADD: return a + b;
        case OP_SUB: return a - b;
        case OP_MUL: return a * b;
        case OP_SHL: return a << b;
        case OP_SHR: return a >> b;
        }
        break;
    }
    }
    *ok = false;
    return 0;
}

static Method *declare_ctor(Class *c, ParamVec *ps) {
    Method *m = new_method(c, "<init>", ty_void);
    m->is_ctor = true;
    m->jname = "<init>";
    if (ps) set_params(m, ps, 0);
    else m->params = xcalloc(1, sizeof(Type *)), m->pmods = xcalloc(1, sizeof(int)), m->defaults = xcalloc(1, sizeof(Node *));
    return m;
}

static void declare_members(Decl *d) {
    Class *c = d->cls;
    cur_decl = d;
    if (d->kind == D_DELEGATE) {
        method_tparams = NULL;
        Method *m = new_method(c, "Invoke", resolve_type(d->ret));
        m->is_abstract = true;
        m->is_virtual = true;
        set_params(m, &d->params, 0);
        c->invoke = m;
        return;
    }
    if (d->kind == D_ENUM) {
        int64_t *vals = xcalloc(d->members.len + 1, sizeof(int64_t));
        int64_t next = 0;
        for (int i = 0; i < d->members.len; i++) {
            Member *mem = d->members.data[i];
            if (mem->init) {
                bool ok = true;
                next = enum_eval(mem->init, d, vals, i, &ok);
                if (!ok) error_at(mem->line, "enum value must be a constant");
            }
            vals[i] = next++;
            Field *f = xcalloc(1, sizeof(Field));
            f->name = f->jname = mem->name;
            f->owner = c;
            f->type = class_type(c, NULL, 0);
            f->is_static = f->is_const = f->readonly = true;
            f->cv_kind = 1;
            f->cv_int = vals[i];
            mem->field = f;
            vpush(c->fields, f);
        }
        return;
    }
    bool has_ctor = false;
    for (int i = 0; i < d->members.len; i++) {
        Member *mem = d->members.data[i];
        method_tparams = &mem->tparams;
        method_member = mem;
        bool st = (mem->mods & (M_STATIC | M_CONST)) || (d->mods & M_STATIC);
        switch (mem->kind) {
        case K_FIELD:
        case K_CONST: {
            Field *f = xcalloc(1, sizeof(Field));
            f->name = f->jname = mem->name;
            f->owner = c;
            f->type = resolve_type(mem->type);
            f->is_static = st;
            f->readonly = mem->mods & (M_READONLY | M_CONST);
            f->decl = mem;
            if (mem->kind == K_CONST) {
                f->is_const = true;
                Node v;
                if (mem->init && is_constant(mem->init, &v)) {
                    if (v.kind == E_STRING) {
                        f->cv_kind = 3;
                        f->cv_str = v.str;
                    } else if (v.kind == E_REAL || v.kind == E_FLOAT) {
                        f->cv_kind = 2;
                        f->cv_dbl = v.dval;
                        if (is_integral(f->type)) f->cv_kind = 1, f->cv_int = (int64_t)v.dval;
                    } else if (v.kind == E_NULL) {
                        f->is_const = false;
                    } else {
                        f->cv_kind = 1;
                        f->cv_int = v.ival;
                        if (f->type->kind == T_DOUBLE || f->type->kind == T_FLOAT || f->type->kind == T_DECIMAL)
                            f->cv_kind = 2, f->cv_dbl = (double)v.ival;
                    }
                } else f->is_const = false; // computed at class initialization
            }
            mem->field = f;
            vpush(c->fields, f);
            break;
        }
        case K_PROPERTY:
        case K_INDEXER: {
            Type *t = resolve_type(mem->type);
            bool iface = c->flags & C_INTERFACE;
            bool abstract = (mem->mods & M_ABSTRACT) || (iface && !mem->get && !mem->set && !st);
            if (mem->auto_prop && !iface && !(mem->mods & M_ABSTRACT)) {
                Field *f = xcalloc(1, sizeof(Field));
                f->name = fmt("<%s>k__BackingField", mem->name);
                f->jname = fmt("%s$backing", mem->name);
                f->owner = c;
                f->type = t;
                f->is_static = st;
                f->decl = mem;
                mem->field = f;
                vpush(c->fields, f);
            }
            if (mem->has_get) {
                Method *g = new_method(c, fmt("get_%s", mem->name), t);
                g->is_static = st;
                g->is_abstract = abstract;
                g->is_virtual = !st && ((mem->mods & (M_VIRTUAL | M_ABSTRACT | M_OVERRIDE)) || iface);
                g->is_override = mem->mods & M_OVERRIDE;
                g->decl = mem;
                set_params(g, &mem->params, 0);
                mem->method = g;
            }
            if (mem->has_set) {
                Method *s = new_method(c, fmt("set_%s", mem->name), ty_void);
                s->is_static = st;
                s->is_abstract = abstract;
                s->is_virtual = !st && ((mem->mods & (M_VIRTUAL | M_ABSTRACT | M_OVERRIDE)) || iface);
                s->is_override = mem->mods & M_OVERRIDE;
                s->decl = mem;
                set_params(s, &mem->params, 1);
                s->params[s->nparams - 1] = t;
                mem->setter = s;
            }
            break;
        }
        case K_METHOD:
        case K_OPERATOR:
        case K_CONVERSION: {
            Method *m = new_method(c, mem->name, ty_void);
            for (int k = 0; k < mem->tparams.len; k++) vpush(m->tparams, mem->tparams.data[k]);
            m->ret = resolve_type(mem->type);
            m->is_static = st || mem->kind != K_METHOD;
            bool iface = c->flags & C_INTERFACE;
            m->is_abstract = (mem->mods & M_ABSTRACT) || (iface && !mem->body && !m->is_static);
            m->is_virtual = !m->is_static && ((mem->mods & (M_VIRTUAL | M_ABSTRACT | M_OVERRIDE)) || iface);
            m->is_override = mem->mods & M_OVERRIDE;
            m->is_private = (mem->mods & M_PRIVATE) && !m->is_static && !m->is_virtual && !iface;
            m->decl = mem;
            if (mem->kind == K_CONVERSION) m->jname = m->name = "op_Implicit";
            set_params(m, &mem->params, 0);
            if (m->ext) c->flags |= C_EXTENSIONS;
            mem->method = m;
            if (!strcmp(mem->name, "Main") && m->is_static) {
                if (main_class && strcmp(main_class, c->name))
                    error_at(mem->line, "more than one Main method (in %s and %s)", main_class, c->name);
                main_class = c->name;
            }
            break;
        }
        case K_CTOR: {
            Method *m = declare_ctor(c, &mem->params);
            m->decl = mem;
            mem->method = m;
            has_ctor = true;
            break;
        }
        case K_SCTOR: break;
        case K_EVENT: break;
        }
    }
    method_tparams = NULL;
    if (d->kind == D_RECORD) {
        // properties from the primary constructor
        for (int i = 0; i < d->params.len; i++) {
            Param *p = d->params.data[i];
            Type *t = resolve_type(p->type);
            Field *f = xcalloc(1, sizeof(Field));
            f->name = fmt("<%s>k__BackingField", p->name);
            f->jname = fmt("%s$backing", p->name);
            f->owner = c;
            f->type = t;
            vpush(c->fields, f);
            Method *g = new_method(c, fmt("get_%s", p->name), t);
            g->is_virtual = true;
            g->params = xcalloc(1, sizeof(Type *));
            g->pmods = xcalloc(1, sizeof(int));
            g->defaults = xcalloc(1, sizeof(Node *));
            g->generated = true;
            Method *st = new_method(c, fmt("set_%s", p->name), ty_void);
            st->is_virtual = true;
            st->nparams = 1;
            st->params = xcalloc(1, sizeof(Type *));
            st->params[0] = t;
            st->pmods = xcalloc(1, sizeof(int));
            st->defaults = xcalloc(1, sizeof(Node *));
            st->generated = true;
        }
        {
            Method *cp = new_method(c, "$copy", class_type(c, NULL, 0));
            cp->generated = true;
            cp->params = xcalloc(1, sizeof(Type *));
        }
        if (d->params.len) {
            Method *m = declare_ctor(c, &d->params);
            m->generated = true;
            has_ctor = true;
        }
        Method *ts = new_method(c, "ToString", ty_string);
        ts->jname = "toString";
        ts->generated = ts->is_virtual = true;
        ts->params = xcalloc(1, sizeof(Type *));
        Method *eq = new_method(c, "Equals", ty_bool);
        eq->jname = "equals";
        eq->generated = eq->is_virtual = true;
        eq->nparams = 1;
        eq->params = xcalloc(1, sizeof(Type *));
        eq->params[0] = ty_object;
        eq->pmods = xcalloc(1, sizeof(int));
        eq->defaults = xcalloc(1, sizeof(Node *));
        Method *hc = new_method(c, "GetHashCode", ty_int);
        hc->jname = "hashCode";
        hc->generated = hc->is_virtual = true;
        hc->params = xcalloc(1, sizeof(Type *));
        // user-defined ToString/Equals win
        for (int i = 0; i < d->members.len; i++) {
            Member *mm = d->members.data[i];
            if (mm->kind != K_METHOD) continue;
            if (!strcmp(mm->name, "ToString") && !mm->params.len) ts->generated = false, ts->name = "$unused", ts->jname = "$unusedToString";
            if (!strcmp(mm->name, "GetHashCode") && !mm->params.len) hc->name = "$unused", hc->jname = "$unusedHash", hc->generated = false;
        }
    }
    if (d->kind == D_STRUCT) {
        Method *eq = new_method(c, "Equals", ty_bool);
        eq->jname = "equals";
        eq->generated = eq->is_virtual = true;
        eq->nparams = 1;
        eq->params = xcalloc(1, sizeof(Type *));
        eq->params[0] = ty_object;
        eq->pmods = xcalloc(1, sizeof(int));
        eq->defaults = xcalloc(1, sizeof(Node *));
        Method *hc = new_method(c, "GetHashCode", ty_int);
        hc->jname = "hashCode";
        hc->generated = hc->is_virtual = true;
        hc->params = xcalloc(1, sizeof(Type *));
        Method *cp = new_method(c, "$copy", class_type(c, NULL, 0));
        cp->generated = true;
        cp->params = xcalloc(1, sizeof(Type *));
        for (int i = 0; i < d->members.len; i++) {
            Member *mm = d->members.data[i];
            if (mm->kind != K_METHOD) continue;
            if (!strcmp(mm->name, "Equals") && mm->params.len == 1) eq->name = "$unused", eq->jname = "$unusedEquals", eq->generated = false;
            if (!strcmp(mm->name, "GetHashCode") && !mm->params.len) hc->name = "$unused", hc->jname = "$unusedHash", hc->generated = false;
        }
    }
    if (!has_ctor && d->kind != D_INTERFACE && !(d->mods & M_STATIC)) {
        Method *m = declare_ctor(c, NULL);
        m->generated = true;
    } else if (d->kind == D_STRUCT) {
        bool has_default = false;
        for (int i = 0; i < c->methods.len; i++)
            if (c->methods.data[i]->is_ctor && !c->methods.data[i]->nparams) has_default = true;
        if (!has_default) declare_ctor(c, NULL)->generated = true;
    }
    for (int i = 0; i < d->nested.len; i++) declare_members(d->nested.data[i]);
}

// Methods that override library methods take their JVM names (ToString ->
// toString, CompareTo -> compareTo).
static void link_overrides(Decl *d) {
    Class *c = d->cls;
    for (int i = 0; i < c->methods.len; i++) {
        Method *m = c->methods.data[i];
        if (m->is_static || m->is_ctor) continue;
        if (!strcmp(m->name, "GetEnumerator") && !m->nparams && is_subclass(c, jvm_class("java/lang/Iterable"))) {
            // IEnumerable<T>.GetEnumerator is Iterable.iterator
            m->jname = "iterator";
            m->is_override = true;
            continue;
        }
        MethodVec v = {0};
        Type *sup = c->super;
        if (sup) collect_methods(sup, m->name, false, true, &v);
        for (int k = 0; k < c->ifaces.len; k++) collect_methods(c->ifaces.data[k], m->name, false, true, &v);
        for (int k = 0; k < v.len; k++) {
            Method *b = v.data[k];
            if (b->nparams != m->nparams) continue;
            // interface/base methods whose parameters are type variables
            bool ok = true;
            for (int p = 0; p < m->nparams; p++) {
                Type *bp = b->params[p];
                if (bp->kind == T_TVAR) continue;
                if (strcmp(descriptor(erasure(bp)), descriptor(erasure(m->params[p])))) ok = false;
            }
            if (!ok) continue;
            if (strcmp(b->jname, m->jname)) m->jname = b->jname;
            m->is_override = true;
            break;
        }
    }
    for (int i = 0; i < d->nested.len; i++) link_overrides(d->nested.data[i]);
}

static void set_cur_decl(Decl *d) {
    cur_decl = d;
}

void declare_all(DeclVec *decls) {
    for (int i = 0; i < decls->len; i++) declare_class_names(decls->data[i]);
    for (int i = 0; i < decls->len; i++) declare_bases(decls->data[i]);
    for (int i = 0; i < decls->len; i++) declare_members(decls->data[i]);
    for (int i = 0; i < decls->len; i++) link_overrides(decls->data[i]);
    set_cur_decl(NULL);
}

void decl_enter(Decl *d) {
    cur_decl = d;
}

Decl *decl_current(void) {
    return cur_decl;
}
