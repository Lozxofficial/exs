// Class loading: finding class files on the class path, parsing them,
// linking (field layout, natives) and initialization, and the type checks
// and method lookups the interpreter needs.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "jvm.h"

// --- class path ---

typedef struct {
    char *path;
    Jar *jar; // 0 for a directory
} PathEntry;

static PathEntry *paths;
static int npaths, nboot;

static void path_insert(const char *entry, int at) {
    size_t n = strlen(entry);
    if (!n) return;
    paths = xrealloc(paths, (npaths + 1) * sizeof(PathEntry));
    memmove(paths + at + 1, paths + at, (npaths - at) * sizeof(PathEntry));
    PathEntry *p = &paths[at];
    p->path = strdup(entry);
    p->jar = 0;
    if (n > 4 && (!strcmp(entry + n - 4, ".jar") || !strcmp(entry + n - 4, ".zip"))) p->jar = jar_open(entry);
    npaths++;
}

// The boot class path (the class library) comes before the class path.
void bootpath_add(const char *entry) {
    path_insert(entry, nboot);
    nboot++;
}

void classpath_add(const char *entry) {
    path_insert(entry, npaths);
}

static uint8_t *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    size_t cap = 4096, n = 0;
    uint8_t *buf = xmalloc(cap);
    size_t r;
    while ((r = fread(buf + n, 1, cap - n, f)) > 0) {
        n += r;
        if (n == cap) buf = xrealloc(buf, cap *= 2);
    }
    fclose(f);
    *len = n;
    return buf;
}

uint8_t *read_class_bytes(const char *name, size_t *len) {
    size_t n = strlen(name);
    char *file = xmalloc(n + 8);
    memcpy(file, name, n);
    strcpy(file + n, ".class");
    uint8_t *data = 0;
    for (int i = 0; i < npaths && !data; i++) {
        if (paths[i].jar) {
            data = jar_get(paths[i].jar, file, len);
        } else {
            char *full = xmalloc(strlen(paths[i].path) + n + 9);
            sprintf(full, "%s/%s", paths[i].path, file);
            data = read_file(full, len);
            free(full);
        }
    }
    free(file);
    return data;
}

// --- parsing ---

typedef struct {
    const uint8_t *p, *end;
} Reader;

static void need(Reader *r, size_t n) {
    if ((size_t)(r->end - r->p) < n) fatal("truncated class file");
}
static uint8_t u1(Reader *r) {
    need(r, 1);
    return *r->p++;
}
static uint16_t u2(Reader *r) {
    need(r, 2);
    uint16_t v = r->p[0] << 8 | r->p[1];
    r->p += 2;
    return v;
}
static uint32_t u4(Reader *r) {
    need(r, 4);
    uint32_t v = (uint32_t)r->p[0] << 24 | r->p[1] << 16 | r->p[2] << 8 | r->p[3];
    r->p += 4;
    return v;
}

static const char *cp_utf8(Class *c, int i) {
    if (i <= 0 || i >= c->cp_count || c->cp[i].tag != CONST_Utf8) fatal("%s: bad constant pool index %d", c->name, i);
    return c->cp[i].v.utf8;
}

static const char *cp_class_name(Class *c, int i) {
    if (i <= 0 || i >= c->cp_count || c->cp[i].tag != CONST_Class) fatal("bad class reference %d", i);
    return cp_utf8(c, c->cp[i].a);
}

int slot_count(const char *desc) {
    int n = 0;
    const char *p = desc + 1;
    while (*p && *p != ')') {
        char t = *p;
        while (*p == '[') p++;
        if (*p == 'L') p = strchr(p, ';');
        if (t == 'J' || t == 'D') n++;
        n++;
        p++;
    }
    return n;
}

static void parse_code(Class *c, Method *m, Reader *r) {
    m->max_stack = u2(r);
    m->max_locals = u2(r);
    m->code_len = u4(r);
    need(r, m->code_len);
    m->code = xmalloc(m->code_len);
    memcpy(m->code, r->p, m->code_len);
    r->p += m->code_len;
    m->nhandlers = u2(r);
    m->handlers = xcalloc(m->nhandlers ? m->nhandlers : 1, sizeof(ExHandler));
    for (int i = 0; i < m->nhandlers; i++) {
        m->handlers[i].start = u2(r);
        m->handlers[i].end = u2(r);
        m->handlers[i].handler = u2(r);
        m->handlers[i].type = u2(r);
    }
    int nattr = u2(r);
    for (int i = 0; i < nattr; i++) {
        const char *name = cp_utf8(c, u2(r));
        uint32_t len = u4(r);
        need(r, len);
        const uint8_t *next = r->p + len;
        if (!strcmp(name, "LineNumberTable")) {
            int n = u2(r);
            m->lines = xrealloc(m->lines, (m->nlines + n) * sizeof(LineNumber));
            for (int k = 0; k < n; k++) {
                m->lines[m->nlines].pc = u2(r);
                m->lines[m->nlines].line = u2(r);
                m->nlines++;
            }
        } else if (!strcmp(name, "LocalVariableTable")) {
            int n = u2(r);
            m->vars = xrealloc(m->vars, (m->nvars + n) * sizeof(LocalVar));
            for (int k = 0; k < n; k++) {
                LocalVar *v = &m->vars[m->nvars++];
                v->start = u2(r);
                v->length = u2(r);
                v->name = cp_utf8(c, u2(r));
                u2(r); // descriptor
                v->slot = u2(r);
            }
        }
        r->p = next;
    }
}

Class *parse_class(const uint8_t *data, size_t len) {
    Reader rd = {data, data + len}, *r = &rd;
    if (u4(r) != 0xCAFEBABE) fatal("not a class file");
    u2(r); // minor
    int major = u2(r);
    if (major > 69) fatal("class file version %d is newer than Java 25 (69)", major);
    Class *c = xcalloc(1, sizeof(Class));
    c->cp_count = u2(r);
    c->cp = xcalloc(c->cp_count, sizeof(CPEntry));
    for (int i = 1; i < c->cp_count; i++) {
        CPEntry *e = &c->cp[i];
        e->tag = u1(r);
        switch (e->tag) {
        case CONST_Utf8: {
            int n = u2(r);
            need(r, n);
            e->v.utf8 = symn((const char *)r->p, n);
            r->p += n;
            break;
        }
        case CONST_Integer: e->v.i = (int32_t)u4(r); break;
        case CONST_Float: {
            uint32_t b = u4(r);
            memcpy(&e->v.f, &b, 4);
            break;
        }
        case CONST_Long:
        case CONST_Double: {
            uint64_t hi = u4(r), lo = u4(r), b = hi << 32 | lo;
            memcpy(&e->v.j, &b, 8);
            i++;
            break;
        }
        case CONST_Class:
        case CONST_String:
        case CONST_MethodType:
        case CONST_Module:
        case CONST_Package: e->a = u2(r); break;
        case CONST_Fieldref:
        case CONST_Methodref:
        case CONST_InterfaceMethodref:
        case CONST_NameAndType:
        case CONST_Dynamic:
        case CONST_InvokeDynamic:
            e->a = u2(r);
            e->b = u2(r);
            break;
        case CONST_MethodHandle:
            e->a = u1(r);
            e->b = u2(r);
            break;
        default: fatal("unknown constant pool tag %d", e->tag);
        }
    }
    c->access = u2(r);
    c->name = cp_class_name(c, u2(r));
    int super = u2(r);
    // the superclass is loaded when linking; keep its name for now
    c->super = super ? (Class *)cp_class_name(c, super) : 0;
    c->ninterfaces = u2(r);
    c->interfaces = xcalloc(c->ninterfaces ? c->ninterfaces : 1, sizeof(Class *));
    for (int i = 0; i < c->ninterfaces; i++) c->interfaces[i] = (Class *)cp_class_name(c, u2(r));
    c->nfields = u2(r);
    c->fields = xcalloc(c->nfields ? c->nfields : 1, sizeof(Field));
    for (int i = 0; i < c->nfields; i++) {
        Field *f = &c->fields[i];
        f->cls = c;
        f->access = u2(r);
        f->name = cp_utf8(c, u2(r));
        f->desc = cp_utf8(c, u2(r));
        int nattr = u2(r);
        for (int k = 0; k < nattr; k++) {
            const char *name = cp_utf8(c, u2(r));
            uint32_t alen = u4(r);
            need(r, alen);
            const uint8_t *next = r->p + alen;
            if (!strcmp(name, "ConstantValue")) f->constant = u2(r);
            r->p = next;
        }
    }
    c->nmethods = u2(r);
    c->methods = xcalloc(c->nmethods ? c->nmethods : 1, sizeof(Method));
    for (int i = 0; i < c->nmethods; i++) {
        Method *m = &c->methods[i];
        m->cls = c;
        m->access = u2(r);
        m->name = cp_utf8(c, u2(r));
        m->desc = cp_utf8(c, u2(r));
        m->arg_slots = slot_count(m->desc) + !(m->access & ACC_STATIC);
        m->ret = strchr(m->desc, ')')[1];
        int nattr = u2(r);
        for (int k = 0; k < nattr; k++) {
            const char *name = cp_utf8(c, u2(r));
            uint32_t alen = u4(r);
            need(r, alen);
            const uint8_t *next = r->p + alen;
            if (!strcmp(name, "Code")) parse_code(c, m, r);
            r->p = next;
        }
    }
    int nattr = u2(r);
    for (int k = 0; k < nattr; k++) {
        const char *name = cp_utf8(c, u2(r));
        uint32_t alen = u4(r);
        need(r, alen);
        const uint8_t *next = r->p + alen;
        if (!strcmp(name, "SourceFile")) {
            c->source_file = cp_utf8(c, u2(r));
        } else if (!strcmp(name, "BootstrapMethods")) {
            c->nbsms = u2(r);
            c->bsms = xcalloc(c->nbsms ? c->nbsms : 1, sizeof(BootstrapMethod));
            for (int i = 0; i < c->nbsms; i++) {
                c->bsms[i].method = u2(r);
                c->bsms[i].nargs = u2(r);
                c->bsms[i].args = xcalloc(c->bsms[i].nargs + 1, sizeof(uint16_t));
                for (int a = 0; a < c->bsms[i].nargs; a++) c->bsms[i].args[a] = u2(r);
            }
        } else if (!strcmp(name, "InnerClasses")) {
            int n = u2(r);
            for (int i = 0; i < n; i++) {
                int inner = u2(r);
                u2(r); // outer
                int iname = u2(r);
                u2(r); // flags
                if (inner && !strcmp(cp_class_name(c, inner), c->name))
                    c->simple_name = iname ? cp_utf8(c, iname) : sym("");
            }
        }
        r->p = next;
    }
    return c;
}

// --- loaded classes ---

#define CLASS_BUCKETS 1024

typedef struct ClassLink {
    Class *c;
    struct ClassLink *next;
} ClassLink;
static ClassLink *table[CLASS_BUCKETS];

static unsigned hash_ptr(const void *p) {
    uintptr_t v = (uintptr_t)p;
    return (unsigned)((v >> 4) ^ (v >> 13)) % CLASS_BUCKETS;
}

Class *find_loaded(const char *name) {
    name = sym(name);
    for (ClassLink *l = table[hash_ptr(name)]; l; l = l->next)
        if (l->c->name == name) return l->c;
    return 0;
}

void add_class(Class *c);
static void register_class(Class *c) {
    ClassLink *l = xmalloc(sizeof(ClassLink));
    l->c = c;
    unsigned h = hash_ptr(c->name);
    l->next = table[h];
    table[h] = l;
    c->next = vm.classes;
    vm.classes = c;
}

static int elem_size(char t) {
    switch (t) {
    case 'Z':
    case 'B': return 1;
    case 'C':
    case 'S': return 2;
    case 'I':
    case 'F': return 4;
    default: return 8;
    }
}

static const char *prim_name(char t) {
    switch (t) {
    case 'Z': return "boolean";
    case 'B': return "byte";
    case 'C': return "char";
    case 'S': return "short";
    case 'I': return "int";
    case 'J': return "long";
    case 'F': return "float";
    case 'D': return "double";
    case 'V': return "void";
    }
    return 0;
}

Class *primitive_class(char type) {
    static Class *prims[128];
    if ((unsigned char)type >= 128 || !prim_name(type)) return 0;
    if (!prims[(int)type]) {
        Class *c = xcalloc(1, sizeof(Class));
        c->name = sym(prim_name(type));
        c->is_primitive = true;
        c->elem_type = type;
        c->access = ACC_PUBLIC | ACC_FINAL | ACC_ABSTRACT;
        c->state = CLASS_INITIALIZED;
        prims[(int)type] = c;
    }
    return prims[(int)type];
}

Class *array_class(Class *elem) {
    if (elem->array_of) return elem->array_of;
    char *name;
    size_t n = strlen(elem->name);
    if (elem->is_primitive) {
        name = xmalloc(3);
        name[0] = '[';
        name[1] = elem->elem_type;
        name[2] = 0;
    } else if (elem->is_array) {
        name = xmalloc(n + 2);
        name[0] = '[';
        strcpy(name + 1, elem->name);
    } else {
        name = xmalloc(n + 4);
        sprintf(name, "[L%s;", elem->name);
    }
    Class *c = find_loaded(name);
    if (!c) {
        c = xcalloc(1, sizeof(Class));
        c->name = sym(name);
        c->is_array = true;
        c->elem_cls = elem;
        c->elem_type = elem->is_primitive ? elem->elem_type : 'L';
        c->elem_size = elem_size(c->elem_type);
        c->super = vm.c_object;
        c->ninterfaces = 2;
        c->interfaces = xcalloc(2, sizeof(Class *));
        c->interfaces[0] = vm.c_cloneable;
        c->interfaces[1] = vm.c_serializable;
        c->access = ACC_PUBLIC | ACC_FINAL | ACC_ABSTRACT;
        c->state = CLASS_INITIALIZED;
        register_class(c);
    }
    free(name);
    elem->array_of = c;
    return c;
}

// The class for a field descriptor (I, Ljava/lang/String;, [[D).
static Class *desc_class(const char *d) {
    if (d[0] == 'L') {
        size_t n = strlen(d);
        char *name = xmalloc(n);
        memcpy(name, d + 1, n - 2);
        name[n - 2] = 0;
        Class *c = load_class(name);
        free(name);
        return c;
    }
    if (d[0] == '[') return load_class(d);
    return primitive_class(d[0]);
}

Class *load_class(const char *name) {
    Class *c = find_loaded(name);
    if (c) return c;
    if (name[0] == '[') {
        Class *e = desc_class(name + 1);
        return e ? array_class(e) : 0;
    }
    size_t len;
    uint8_t *data = read_class_bytes(name, &len);
    if (!data) {
        char *dotted = strdup(name);
        for (char *p = dotted; *p; p++)
            if (*p == '/') *p = '.';
        throw_new("java/lang/NoClassDefFoundError", dotted);
        free(dotted);
        return 0;
    }
    c = parse_class(data, len);
    free(data);
    if (strcmp(c->name, sym(name)) != 0) fatal("%s.class holds class %s", name, c->name);
    register_class(c);
    if (vm.verbose) fprintf(stderr, "[loaded %s]\n", c->name);
    if (!link_class(c)) return 0;
    return c;
}

// A class made by the VM (lambdas): known to the collector, not found by name.
void add_class(Class *c) {
    c->next = vm.classes;
    vm.classes = c;
}

// Linking: the superclass and interfaces, the field layout, natives.
bool link_class(Class *c) {
    if (c->state >= CLASS_LINKED) return true;
    if (c->super) {
        Class *s = load_class((const char *)c->super);
        if (!s) return false;
        c->super = s;
    }
    for (int i = 0; i < c->ninterfaces; i++) {
        Class *s = load_class((const char *)c->interfaces[i]);
        if (!s) return false;
        c->interfaces[i] = s;
    }
    c->instance_slots = c->super ? c->super->instance_slots : 0;
    for (int i = 0; i < c->nfields; i++) {
        Field *f = &c->fields[i];
        f->slot = (f->access & ACC_STATIC) ? c->nstatics++ : c->instance_slots++;
    }
    c->statics = xcalloc(c->nstatics ? c->nstatics : 1, sizeof(Slot));
    for (int i = 0; i < c->nfields; i++) {
        Field *f = &c->fields[i];
        if (!(f->access & ACC_STATIC) || !f->constant) continue;
        CPEntry *e = &c->cp[f->constant];
        Slot *s = &c->statics[f->slot];
        switch (e->tag) {
        case CONST_Integer: s->i = e->v.i; break;
        case CONST_Float: s->f = e->v.f; break;
        case CONST_Long: s->j = e->v.j; break;
        case CONST_Double: s->d = e->v.d; break;
        case CONST_String: break; // set when initialized (it needs the String class)
        }
    }
    for (int i = 0; i < c->nmethods; i++) {
        Method *m = &c->methods[i];
        if (m->access & ACC_NATIVE) m->native = find_native(c->name, m->name, m->desc);
    }
    c->state = CLASS_LINKED;
    return true;
}

bool init_class(Class *c) {
    if (c->state == CLASS_INITIALIZED || c->state == CLASS_INITIALIZING) return true;
    if (c->state == CLASS_ERROR) {
        throw_fmt("java/lang/NoClassDefFoundError", "Could not initialize class %s", java_name(c));
        return false;
    }
    if (!link_class(c)) return false;
    c->state = CLASS_INITIALIZING;
    if (c->super && !(c->access & ACC_INTERFACE) && !init_class(c->super)) {
        c->state = CLASS_ERROR;
        return false;
    }
    for (int i = 0; i < c->nfields; i++) {
        Field *f = &c->fields[i];
        if ((f->access & ACC_STATIC) && f->constant && c->cp[f->constant].tag == CONST_String)
            c->statics[f->slot].l = cp_string(c, f->constant);
    }
    Method *clinit = find_method(c, sym("<clinit>"), sym("()V"));
    if (clinit) {
        call(clinit, 0);
        if (vm.exc) {
            c->state = CLASS_ERROR;
            if (!instance_of(vm.exc, load_class("java/lang/Error"))) {
                Object *cause = vm.exc;
                vm.exc = 0;
                Slot a[1] = {{.l = cause}};
                Object *e = new_instance("java/lang/ExceptionInInitializerError", "(Ljava/lang/Throwable;)V", a);
                if (e) vm.exc = e;
            }
            return false;
        }
    }
    c->state = CLASS_INITIALIZED;
    return true;
}

// --- lookups ---

Field *find_field(Class *c, const char *name, const char *desc) {
    for (; c; c = c->super) {
        for (int i = 0; i < c->nfields; i++)
            if (c->fields[i].name == name && (!desc || c->fields[i].desc == desc)) return &c->fields[i];
        for (int i = 0; i < c->ninterfaces; i++) {
            Field *f = find_field(c->interfaces[i], name, desc);
            if (f) return f;
        }
    }
    return 0;
}

Method *find_method(Class *c, const char *name, const char *desc) {
    for (int i = 0; i < c->nmethods; i++)
        if (c->methods[i].name == name && c->methods[i].desc == desc) return &c->methods[i];
    return 0;
}

static Method *find_in_interfaces(Class *c, const char *name, const char *desc, bool want_default);

// Method resolution (JVMS 5.4.3.3 and 5.4.3.4): the class and its
// superclasses, then the interfaces.
Method *resolve_method(Class *c, const char *name, const char *desc) {
    if (c->is_array) c = vm.c_object;
    for (Class *k = c; k; k = k->super) {
        Method *m = find_method(k, name, desc);
        if (m) return m;
    }
    Method *m = find_in_interfaces(c, name, desc, true);
    if (!m) m = find_in_interfaces(c, name, desc, false);
    if (!m && (c->access & ACC_INTERFACE)) m = find_method(vm.c_object, name, desc);
    return m;
}

static bool interface_extends(Class *a, Class *b) { // a is a subinterface of b
    return a != b && is_subclass(a, b);
}

// The maximally specific method from the superinterfaces of c and its
// superclasses: with want_default, a non-abstract one.
static Method *find_in_interfaces(Class *c, const char *name, const char *desc, bool want_default) {
    Method *best = 0;
    for (Class *k = c; k; k = k->super) {
        for (int i = 0; i < k->ninterfaces; i++) {
            Class *in = k->interfaces[i];
            Method *m = find_method(in, name, desc);
            if (m && ((m->access & (ACC_STATIC | ACC_PRIVATE)) || (want_default && (m->access & ACC_ABSTRACT))))
                m = 0;
            if (!m) m = find_in_interfaces(in, name, desc, want_default);
            if (m && (!best || interface_extends(m->cls, best->cls))) best = m;
        }
    }
    return best;
}

// The method a virtual or interface call runs on an object of class rc.
typedef struct VEntry {
    const char *name, *desc;
    Method *m;
    struct VEntry *next;
} VEntry;
struct VCache {
    VEntry *b[32];
};

Method *find_virtual(Class *rc, const char *name, const char *desc) {
    if (rc->is_array) rc = vm.c_object;
    if (!rc->vcache) rc->vcache = xcalloc(1, sizeof(struct VCache));
    unsigned h = (unsigned)(((uintptr_t)name >> 3) ^ ((uintptr_t)desc >> 5)) % 32;
    for (VEntry *e = rc->vcache->b[h]; e; e = e->next)
        if (e->name == name && e->desc == desc) return e->m;
    Method *found = 0;
    for (Class *k = rc; k && !found; k = k->super) {
        Method *m = find_method(k, name, desc);
        if (m && !(m->access & ACC_STATIC)) found = m;
    }
    if (!found || (found->access & ACC_ABSTRACT)) {
        Method *d = find_in_interfaces(rc, name, desc, true);
        if (d) found = d;
    }
    VEntry *e = xmalloc(sizeof(VEntry));
    *e = (VEntry){name, desc, found, rc->vcache->b[h]};
    rc->vcache->b[h] = e;
    return found;
}

bool is_subclass(Class *s, Class *t) {
    if (s == t || t == vm.c_object) return !s->is_primitive || s == t;
    if (s->is_array) {
        if (t == vm.c_cloneable || t == vm.c_serializable) return true;
        if (!t->is_array) return false;
        Class *se = s->elem_cls, *te = t->elem_cls;
        if (se->is_primitive || te->is_primitive) return se == te;
        return is_subclass(se, te);
    }
    for (Class *k = s; k; k = k->super) {
        if (k == t) return true;
        for (int i = 0; i < k->ninterfaces; i++)
            if (is_subclass(k->interfaces[i], t)) return true;
    }
    return false;
}

bool instance_of(Object *o, Class *t) {
    return o && t && is_subclass(o->cls, t);
}

const char *java_name(Class *c) {
    static struct Dot {
        Class *c;
        const char *name;
        struct Dot *next;
    } *names;
    for (struct Dot *d = names; d; d = d->next)
        if (d->c == c) return d->name;
    char *n = strdup(c->name);
    for (char *p = n; *p; p++)
        if (*p == '/') *p = '.';
    struct Dot *d = xmalloc(sizeof *d);
    *d = (struct Dot){c, sym(n), names};
    names = d;
    free(n);
    return d->name;
}

const char *simple_name(Class *c) {
    if (c->is_array) {
        const char *e = simple_name(c->elem_cls);
        char *n = xmalloc(strlen(e) + 3);
        sprintf(n, "%s[]", e);
        const char *s = sym(n);
        free(n);
        return s;
    }
    if (c->simple_name) return c->simple_name;
    const char *n = c->name, *slash = strrchr(n, '/');
    if (slash) n = slash + 1;
    // a lambda class: Main$$Lambda/0x...: keep Main$$Lambda
    const char *lam = strstr(c->name, "$$Lambda");
    if (lam) {
        const char *start = strrchr(c->name, '/');
        start = start && start < lam ? start + 1 : c->name;
        return symn(start, lam + 8 - start);
    }
    const char *dollar = strrchr(n, '$');
    if (dollar) {
        n = dollar + 1;
        while (*n >= '0' && *n <= '9') n++; // anonymous classes have no simple name
    }
    return sym(n);
}

Object *class_mirror(Class *c) {
    if (!c->mirror) {
        if (!vm.c_class) return 0;
        Object *m = alloc_object(vm.c_class);
        FIELDS(m)[vm.f_class_vmref].j = (int64_t)(intptr_t)c;
        c->mirror = m;
    }
    return c->mirror;
}

Class *mirror_class(Object *mirror) {
    return mirror ? (Class *)(intptr_t)FIELDS(mirror)[vm.f_class_vmref].j : 0;
}
