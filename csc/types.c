// Types: construction, names, descriptors, substitution and conversions.
#include <stdlib.h>
#include <string.h>
#include "csc.h"

Type *ty_void, *ty_bool, *ty_byte, *ty_sbyte, *ty_char, *ty_short, *ty_ushort, *ty_int, *ty_uint,
    *ty_long, *ty_ulong, *ty_float, *ty_double, *ty_decimal, *ty_null, *ty_error;
Type *ty_object, *ty_string;

Type *new_type(int kind) {
    Type *t = xcalloc(1, sizeof(Type));
    t->kind = kind;
    return t;
}

static Class *lib_class(const char *name) {
    Class *c = lookup_class_jvm(name);
    if (!c) fatal("%s is missing from the class library", name);
    return c;
}

void types_init(void) {
    ty_void = new_type(T_VOID);
    ty_bool = new_type(T_BOOL);
    ty_byte = new_type(T_BYTE);
    ty_sbyte = new_type(T_SBYTE);
    ty_char = new_type(T_CHAR);
    ty_short = new_type(T_SHORT);
    ty_ushort = new_type(T_USHORT);
    ty_int = new_type(T_INT);
    ty_uint = new_type(T_UINT);
    ty_long = new_type(T_LONG);
    ty_ulong = new_type(T_ULONG);
    ty_float = new_type(T_FLOAT);
    ty_double = new_type(T_DOUBLE);
    ty_decimal = new_type(T_DECIMAL);
    ty_null = new_type(T_NULL);
    ty_error = new_type(T_ERROR);
    ty_object = new_type(T_CLASS);
    ty_string = new_type(T_CLASS);
    ty_object->cls = lib_class("java/lang/Object");
    ty_string->cls = lib_class("java/lang/String");
}

Type *class_type(Class *c, Type **args, int nargs) {
    if (!nargs && ty_object && c == ty_object->cls) return ty_object;
    if (!nargs && ty_string && c == ty_string->cls) return ty_string;
    // library classes are read when first named, so that flags like C_INTERFACE are known
    if (c->from_lib && !c->loaded) load_members(c);
    Type *t = new_type(c->flags & C_ENUM ? T_ENUM : T_CLASS);
    t->cls = c;
    t->args = args;
    t->nargs = nargs;
    return t;
}

Type *array_of(Type *elem) {
    Type *t = new_type(T_ARRAY);
    t->elem = elem;
    return t;
}

// T[,]: nested JVM arrays; the outermost type remembers the rank
Type *md_array_of(Type *base, int rank) {
    Type *t = base;
    for (int i = 0; i < rank; i++) t = array_of(t);
    if (rank > 1) t->rank = rank;
    return t;
}

// the element type of T[,] (or of T[])
Type *md_base(Type *t) {
    int n = t->rank > 1 ? t->rank : 1;
    for (int i = 0; i < n; i++) t = t->elem;
    return t;
}

Type *tvar(const char *name, Type *bound) {
    Type *t = new_type(T_TVAR);
    t->tvname = (char *)name;
    t->bound = bound;
    return t;
}

bool is_prim(Type *t) {
    return t->kind >= T_BOOL && t->kind <= T_DECIMAL;
}
bool is_numeric(Type *t) {
    return t->kind >= T_BYTE && t->kind <= T_DECIMAL;
}
bool is_integral(Type *t) {
    return t->kind >= T_BYTE && t->kind <= T_ULONG;
}
bool is_wide(Type *t) {
    return t->kind == T_LONG || t->kind == T_ULONG || t->kind == T_DOUBLE || t->kind == T_DECIMAL;
}
bool is_ref(Type *t) {
    return t->kind == T_CLASS || t->kind == T_ARRAY || t->kind == T_TVAR || t->kind == T_NULL;
}
bool is_string(Type *t) {
    return t->kind == T_CLASS && t->cls == ty_string->cls;
}
bool is_class(Type *t, const char *name) {
    return t->kind == T_CLASS && !strcmp(t->cls->name, name);
}
bool is_struct(Type *t) {
    return t->kind == T_CLASS && (t->cls->flags & C_STRUCT);
}
bool is_delegate(Type *t) {
    return t->kind == T_CLASS && (t->cls->flags & C_DELEGATE);
}
bool is_enum(Type *t) {
    return t->kind == T_ENUM;
}
Type *enum_base(Type *t) {
    (void)t;
    return ty_int;
}

bool same_type(Type *a, Type *b) {
    if (a == b) return true;
    if (a->kind != b->kind) return false;
    switch (a->kind) {
    case T_ENUM: return a->cls == b->cls;
    case T_CLASS:
        if (a->cls != b->cls || a->nargs != b->nargs) return false;
        for (int i = 0; i < a->nargs; i++)
            if (!same_type(a->args[i], b->args[i])) return false;
        return true;
    case T_ARRAY: return (a->rank > 1) == (b->rank > 1) && same_type(a->elem, b->elem);
    case T_TVAR: return !strcmp(a->tvname, b->tvname);
    }
    return true;
}

char *type_name(Type *t) {
    static const char *names[] = {"void", "bool", "byte", "sbyte", "char", "short", "ushort",
                                  "int", "uint", "long", "ulong", "float", "double", "decimal",
                                  "null"};
    if (t->kind <= T_NULL) return (char *)names[t->kind];
    switch (t->kind) {
    case T_CLASS: {
        if (t == ty_object || t->cls == ty_object->cls) return "object";
        if (is_string(t)) return "string";
        if (!t->nargs) return t->cls->csname;
        char *s = fmt("%s<", t->cls->csname);
        for (int i = 0; i < t->nargs; i++) s = fmt("%s%s%s", s, i ? ", " : "", type_name(t->args[i]));
        return fmt("%s>", s);
    }
    case T_ARRAY:
        if (t->rank > 1) {
            char *commas = "";
            for (int i = 1; i < t->rank; i++) commas = fmt("%s,", commas);
            return fmt("%s[%s]", type_name(md_base(t)), commas);
        }
        return fmt("%s[]", type_name(t->elem));
    case T_TVAR: return t->tvname;
    case T_ENUM: return t->cls->csname;
    case T_LAMBDA: return "lambda expression";
    case T_GROUP: return "method group";
    }
    return "?";
}

Type *erasure(Type *t) {
    if (t->kind == T_TVAR) return t->bound ? erasure(t->bound) : ty_object;
    if (t->kind == T_ARRAY) {
        Type *e = erasure(t->elem);
        return e == t->elem ? t : array_of(e);
    }
    return t;
}

static char *desc_in(Type *t, bool in_array) {
    switch (t->kind) {
    case T_VOID: return "V";
    case T_BOOL: return "Z";
    case T_BYTE: return in_array ? "B" : "I";
    case T_SBYTE: return "B";
    case T_CHAR: return "C";
    case T_SHORT: return "S";
    case T_USHORT: return "C";
    case T_INT: case T_UINT: return "I";
    case T_LONG: case T_ULONG: return "J";
    case T_FLOAT: return "F";
    case T_DOUBLE: case T_DECIMAL: return "D";
    case T_ENUM: return "I";
    case T_CLASS: return fmt("L%s;", t->cls->name);
    case T_ARRAY: return fmt("[%s", desc_in(t->elem, true));
    case T_TVAR: return desc_in(erasure(t), in_array);
    case T_NULL: return "Ljava/lang/Object;";
    }
    return "Ljava/lang/Object;";
}

char *descriptor(Type *t) {
    return desc_in(t, false);
}

char *method_desc(Method *m) {
    if (m->desc) return m->desc;
    char *s = "(";
    for (int i = 0; i < m->nparams; i++) s = fmt("%s%s", s, descriptor(m->params[i]));
    return m->desc = fmt("%s)%s", s, m->is_ctor ? "V" : descriptor(m->ret));
}

static Class *box_class(const char *n) {
    return lookup_class_jvm(n);
}

Type *box_type(Type *t) {
    const char *n = NULL;
    switch (t->kind) {
    case T_BOOL: n = "java/lang/Boolean"; break;
    case T_SBYTE: n = "java/lang/Byte"; break;
    case T_BYTE: n = "java/lang/Integer"; break;
    case T_CHAR: n = "java/lang/Character"; break;
    case T_SHORT: n = "java/lang/Short"; break;
    case T_USHORT: n = "java/lang/Character"; break;
    case T_INT: case T_UINT: n = "java/lang/Integer"; break;
    case T_LONG: case T_ULONG: n = "java/lang/Long"; break;
    case T_FLOAT: n = "java/lang/Float"; break;
    case T_DOUBLE: case T_DECIMAL: n = "java/lang/Double"; break;
    case T_ENUM: n = "System/Enum"; break;
    default: return t;
    }
    return class_type(box_class(n), NULL, 0);
}

// The primitive type a box class holds, or NULL.
Type *unbox_type(Type *t) {
    if (t->kind != T_CLASS) return NULL;
    const char *n = t->cls->name;
    if (strncmp(n, "java/lang/", 10)) return NULL;
    n += 10;
    if (!strcmp(n, "Boolean")) return ty_bool;
    if (!strcmp(n, "Byte")) return ty_sbyte;
    if (!strcmp(n, "Character")) return ty_char;
    if (!strcmp(n, "Short")) return ty_short;
    if (!strcmp(n, "Integer")) return ty_int;
    if (!strcmp(n, "Long")) return ty_long;
    if (!strcmp(n, "Float")) return ty_float;
    if (!strcmp(n, "Double")) return ty_double;
    return NULL;
}

Type *subst(Type *t, StrVec *names, Type **args) {
    if (!t || !names || !names->len || !args) return t;
    switch (t->kind) {
    case T_TVAR:
        for (int i = 0; i < names->len; i++)
            if (!strcmp(names->data[i], t->tvname)) return args[i] ? args[i] : t;
        return t;
    case T_ARRAY: {
        Type *e = subst(t->elem, names, args);
        return e == t->elem ? t : array_of(e);
    }
    case T_CLASS: {
        if (!t->nargs) return t;
        Type **a = xmalloc(t->nargs * sizeof(Type *));
        bool changed = false;
        for (int i = 0; i < t->nargs; i++) {
            a[i] = subst(t->args[i], names, args);
            if (a[i] != t->args[i]) changed = true;
        }
        if (!changed) {
            free(a);
            return t;
        }
        return class_type(t->cls, a, t->nargs);
    }
    }
    return t;
}

static Type *class_super(Class *c) {
    load_members(c);
    if (c->super) return c->super;
    if (c == ty_object->cls) return NULL;
    if (c->flags & C_INTERFACE) return ty_object;
    return ty_object;
}

// The view of type t as its supertype `target` (with type arguments), or NULL.
Type *super_view(Type *t, Class *target) {
    if (t->kind == T_TVAR) return super_view(t->cbound ? t->cbound : t->bound ? t->bound : ty_object, target);
    if (t->kind != T_CLASS) {
        if (target == ty_object->cls) return ty_object;
        return NULL;
    }
    if (t->cls == target) return t;
    Class *c = t->cls;
    load_members(c);
    Type **args = t->nargs == c->tparams.len ? t->args : NULL;
    Type *s = class_super(c);
    if (s && s->cls != c) {
        Type *r = super_view(subst(s, &c->tparams, args), target);
        if (r) return r;
    }
    for (int i = 0; i < c->ifaces.len; i++) {
        Type *r = super_view(subst(c->ifaces.data[i], &c->tparams, args), target);
        if (r) return r;
    }
    return NULL;
}

bool is_subclass(Class *a, Class *b) {
    if (a == b || b == ty_object->cls) return true;
    return super_view(class_type(a, NULL, 0), b) != NULL;
}

// The type of a member declared in `owner` with type t, seen through recv.
Type *member_type(Type *recv, Class *owner, Type *t) {
    if (!recv || !owner->tparams.len) return t;
    Type *v = super_view(recv, owner);
    if (!v || v->nargs != owner->tparams.len) {
        // raw use: type variables become their erasure
        return t;
    }
    return subst(t, &owner->tparams, v->args);
}

static int rank_num(Type *t) {
    switch (t->kind) {
    case T_SBYTE: case T_BYTE: return 1;
    case T_SHORT: case T_USHORT: case T_CHAR: return 2;
    case T_INT: case T_UINT: return 3;
    case T_LONG: case T_ULONG: return 4;
    case T_FLOAT: return 5;
    case T_DOUBLE: return 6;
    case T_DECIMAL: return 7;
    }
    return 0;
}

static bool const_fits(Node *e, Type *to) {
    if (!e || e->kind != E_INT) return false;
    int64_t v = e->ival;
    switch (to->kind) {
    case T_SBYTE: return v >= -128 && v <= 127;
    case T_BYTE: return v >= 0 && v <= 255;
    case T_SHORT: return v >= -32768 && v <= 32767;
    case T_USHORT: case T_CHAR: return v >= 0 && v <= 65535 && to->kind != T_CHAR;
    case T_UINT: case T_ULONG: return v >= 0;
    }
    return false;
}

// Implicit numeric conversions (C# spec 10.2.3).
static bool numeric_widen(Type *f, Type *t) {
    int a = f->kind, b = t->kind;
    if (a == b) return true;
    switch (a) {
    case T_SBYTE: return b == T_SHORT || b == T_INT || b == T_LONG || b >= T_FLOAT;
    case T_BYTE: return b == T_SHORT || b == T_USHORT || b == T_INT || b == T_UINT || b == T_LONG || b == T_ULONG || b >= T_FLOAT;
    case T_SHORT: return b == T_INT || b == T_LONG || b >= T_FLOAT;
    case T_USHORT: case T_CHAR:
        return b == T_INT || b == T_UINT || b == T_LONG || b == T_ULONG || b >= T_FLOAT ||
               (a == T_CHAR && b == T_USHORT);
    case T_INT: return b == T_LONG || b >= T_FLOAT;
    case T_UINT: return b == T_LONG || b == T_ULONG || b >= T_FLOAT;
    case T_LONG: case T_ULONG: return b >= T_FLOAT;
    case T_FLOAT: return b == T_DOUBLE;
    }
    return false;
}

Type *numeric_promote(Type *a, Type *b) {
    if (a->kind == T_DECIMAL || b->kind == T_DECIMAL) return ty_decimal;
    if (a->kind == T_DOUBLE || b->kind == T_DOUBLE) return ty_double;
    if (a->kind == T_FLOAT || b->kind == T_FLOAT) return ty_float;
    if (a->kind == T_ULONG || b->kind == T_ULONG) return ty_ulong;
    if (a->kind == T_LONG || b->kind == T_LONG) return ty_long;
    if ((a->kind == T_UINT && (b->kind == T_SBYTE || b->kind == T_SHORT || b->kind == T_INT)) ||
        (b->kind == T_UINT && (a->kind == T_SBYTE || a->kind == T_SHORT || a->kind == T_INT)))
        return ty_long;
    if (a->kind == T_UINT || b->kind == T_UINT) return ty_uint;
    return ty_int;
}

static bool is_iterable(Type *t) {
    return is_class(t, "java/lang/Iterable");
}

static int depth_to(Class *c, Class *target, int d) {
    if (!c || d > 30) return 99;
    if (c == target) return d;
    load_members(c);
    int best = 99;
    if (c->super && c->super->kind == T_CLASS && c->super->cls != c) {
        int r = depth_to(c->super->cls, target, d + 1);
        if (r < best) best = r;
    }
    for (int i = 0; i < c->ifaces.len; i++) {
        int r = depth_to(c->ifaces.data[i]->cls, target, d + 1);
        if (r < best) best = r;
    }
    return best;
}

// The cost of an implicit conversion, or -1 if there is none. Smaller is
// better: 0 identity, 10+ widening and reference conversions (nearer is
// better), 30 boxing, 39-40 to object, 50 wrapping an array as IEnumerable.
int conversion_cost(Type *from, Type *to, Node *e) {
    if (from->kind == T_ERROR || to->kind == T_ERROR) return 0;
    if (same_type(from, to)) return 0;
    if (from->kind == T_TVAR && to->kind == T_TVAR) return !strcmp(from->tvname, to->tvname) ? 0 : -1;
    if (to->kind == T_TVAR) return from->kind == T_NULL ? 10 : -1;
    if (from->kind == T_NULL) return is_ref(to) ? 10 : -1;
    if (from->kind == T_LAMBDA || from->kind == T_GROUP)
        return is_delegate(to) || (to->kind == T_CLASS && (to->cls->flags & C_INTERFACE)) ? 10 : -1;
    if (is_enum(from)) {
        if (to->kind == T_CLASS && to->cls == ty_object->cls) return 40;
        if (is_class(to, "System/Enum") || is_class(to, "java/lang/Comparable")) return 30;
        return -1;
    }
    if (is_enum(to)) return e && e->kind == E_INT && e->ival == 0 ? 20 : -1;
    if (is_numeric(from) && is_numeric(to)) {
        if (numeric_widen(from, to)) return 10 + rank_num(to) - rank_num(from);
        if (const_fits(e, to)) return 10 + (rank_num(to) > 3 ? rank_num(to) - 3 : 3 - rank_num(to));
        return -1;
    }
    if (is_prim(from)) {
        if (to->kind == T_CLASS) {
            Type *b = box_type(from);
            if (same_type(b, to)) return 30;
            if (to->cls == ty_object->cls) return 40;
            Type *u = unbox_type(to);
            if (u && is_numeric(from) && numeric_widen(from, u)) return 36;
            if (super_view(b, to->cls)) return 35;
        }
        return -1;
    }
    if (is_prim(to)) return -1; // unboxing is explicit
    if (to->kind == T_CLASS && to->cls == ty_object->cls) return from->kind == T_TVAR ? 11 : 39;
    if (from->kind == T_TVAR) {
        if (from->cbound || from->bound) {
            int c = conversion_cost(from->cbound ? from->cbound : from->bound, to, NULL);
            return c < 0 ? -1 : c + 1;
        }
        return -1;
    }
    if (from->kind == T_ARRAY) {
        if (to->kind == T_ARRAY) {
            if (is_ref(from->elem) && is_ref(to->elem)) return conversion_cost(from->elem, to->elem, NULL) >= 0 ? 10 : -1;
            return -1;
        }
        if (is_iterable(to) || is_class(to, "System/Collections/Generic/IList") ||
            is_class(to, "System/Collections/Generic/ICollection") || is_class(to, "System/Collections/Generic/IReadOnlyList")) {
            if (to->nargs == 1 && to->args[0]->kind != T_TVAR && !same_type(box_type(from->elem), box_type(to->args[0])) &&
                !(is_ref(from->elem) && conversion_cost(from->elem, to->args[0], NULL) >= 0))
                return -1;
            return 50;
        }
        return -1;
    }
    if (is_string(from) && is_iterable(to)) {
        if (to->nargs == 1 && to->args[0]->kind != T_CHAR && to->args[0]->kind != T_TVAR &&
            !is_class(to->args[0], "java/lang/Character"))
            return -1;
        return 50;
    }
    if (from->kind == T_CLASS && to->kind == T_CLASS) {
        Type *v = super_view(from, to->cls);
        if (!v) return -1;
        int cost = 10 + depth_to(from->cls, to->cls, 0);
        if (!to->nargs || !v->nargs) return cost;
        for (int i = 0; i < to->nargs && i < v->nargs; i++) {
            Type *a = v->args[i], *b = to->args[i];
            if (same_type(box_type(a), box_type(b))) continue;
            if (is_ref(a) && is_ref(b) && conversion_cost(a, b, NULL) >= 0 &&
                (is_iterable(to) || is_class(to, "System/Collections/Generic/IReadOnlyList")))
                continue;
            if (b->kind == T_TVAR || a->kind == T_TVAR) continue;
            return -1;
        }
        return cost;
    }
    return -1;
}

bool implicit_ok(Type *from, Type *to, Node *e) {
    return conversion_cost(from, to, e) >= 0;
}
