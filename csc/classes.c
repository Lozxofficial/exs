// Library classes: jar reading, class file parsing (descriptors and generic
// signatures), and the class registry.
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include "csc.h"
#include "../user/pkg/pkg.h"

typedef struct {
    char *name;
    uint32_t offset, csize, size, crc;
    uint16_t method;
    int jar;
} JarEntry;

typedef struct {
    char *path;
    uint8_t *data;
    size_t len;
    bool runtime; // copied into the output
} Jar;

static VEC(Jar) jars;
StrVec lib_jars;

// name -> entry (all jars), open addressing
static JarEntry *ents;
static int nents, entcap;
static int *ehash;
static int ehcap;

static uint32_t hstr(const char *s) {
    uint32_t h = 2166136261u;
    while (*s) h = (h ^ (uint8_t)*s++) * 16777619u;
    return h;
}

static void ehash_rebuild(void) {
    ehcap = ehcap ? ehcap * 2 : 4096;
    free(ehash);
    ehash = xmalloc(ehcap * sizeof(int));
    for (int i = 0; i < ehcap; i++) ehash[i] = -1;
    for (int i = 0; i < nents; i++) {
        uint32_t h = hstr(ents[i].name) & (ehcap - 1);
        while (ehash[h] >= 0) h = (h + 1) & (ehcap - 1);
        ehash[h] = i;
    }
}

static JarEntry *entry_find(const char *name) {
    if (!ehcap) return NULL;
    uint32_t h = hstr(name) & (ehcap - 1);
    while (ehash[h] >= 0) {
        if (!strcmp(ents[ehash[h]].name, name)) return &ents[ehash[h]];
        h = (h + 1) & (ehcap - 1);
    }
    return NULL;
}

static uint16_t le16(const uint8_t *p) {
    return p[0] | p[1] << 8;
}
static uint32_t le32(const uint8_t *p) {
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

// packages (directories) seen in the jars, for namespace lookups
static StrVec packages;

static void add_package(const char *entry) {
    const char *slash = strrchr(entry, '/');
    if (!slash) return;
    char *pkg = xstrndup(entry, slash - entry);
    for (;;) {
        bool seen = false;
        for (int i = 0; i < packages.len; i++)
            if (!strcmp(packages.data[i], pkg)) seen = true;
        if (seen) return;
        vpush(packages, pkg);
        char *s = strrchr(pkg, '/');
        if (!s) return;
        pkg = xstrndup(pkg, s - pkg);
    }
}

bool package_exists(const char *ns) {
    for (int i = 0; i < packages.len; i++)
        if (!strcmp(packages.data[i], ns)) return true;
    return false;
}

void add_jar(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) fatal("cannot open %s", path);
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *data = xmalloc(len);
    if (fread(data, 1, len, f) != (size_t)len) fatal("cannot read %s", path);
    fclose(f);
    // end of central directory
    long e = len - 22;
    while (e >= 0 && le32(data + e) != 0x06054b50) e--;
    if (e < 0) fatal("%s is not a jar", path);
    int n = le16(data + e + 10);
    uint32_t cd = le32(data + e + 16);
    Jar j = {xstrdup(path), data, len, jars.len == 0};
    int ji = jars.len;
    vpush(jars, j);
    uint8_t *p = data + cd;
    for (int i = 0; i < n; i++) {
        if (le32(p) != 0x02014b50) fatal("%s: bad central directory", path);
        JarEntry en;
        en.method = le16(p + 10);
        en.crc = le32(p + 16);
        en.csize = le32(p + 20);
        en.size = le32(p + 24);
        int nl = le16(p + 28), xl = le16(p + 30), cl = le16(p + 32);
        en.offset = le32(p + 42);
        en.name = xstrndup((char *)p + 46, nl);
        en.jar = ji;
        p += 46 + nl + xl + cl;
        if (entry_find(en.name)) continue; // the first jar wins
        if (nents == entcap) {
            entcap = entcap ? entcap * 2 : 1024;
            ents = xrealloc(ents, entcap * sizeof(JarEntry));
        }
        ents[nents++] = en;
        if (nents * 2 >= ehcap) ehash_rebuild();
        else {
            uint32_t h = hstr(en.name) & (ehcap - 1);
            while (ehash[h] >= 0) h = (h + 1) & (ehcap - 1);
            ehash[h] = nents - 1;
        }
        if (strlen(en.name) > 6 && !strcmp(en.name + strlen(en.name) - 6, ".class")) add_package(en.name);
    }
    vpush(lib_jars, xstrdup(path));
}

static uint8_t *entry_data(JarEntry *e, size_t *len) {
    Jar *j = &jars.data[e->jar];
    uint8_t *lh = j->data + e->offset;
    uint8_t *d = lh + 30 + le16(lh + 26) + le16(lh + 28);
    if (e->method == 0) {
        uint8_t *r = xmalloc(e->size);
        memcpy(r, d, e->size);
        *len = e->size;
        return r;
    }
    const char *err;
    uint8_t *r = inflate(d, e->csize, len, &err);
    if (!r) fatal("%s: %s: %s", j->path, e->name, err);
    return r;
}

uint8_t *jar_read(const char *jname, size_t *len, const char **which) {
    char *n = fmt("%s.class", jname);
    JarEntry *e = entry_find(n);
    free(n);
    if (!e) return NULL;
    if (which) *which = jars.data[e->jar].path;
    return entry_data(e, len);
}

// Copies every class of the runtime jar (the first one) into the output.
void copy_runtime_into(void *zp) {
    Zip *z = zp;
    for (int i = 0; i < nents; i++) {
        JarEntry *e = &ents[i];
        if (e->jar != 0 || !strncmp(e->name, "META-INF/", 9) || e->name[strlen(e->name) - 1] == '/') continue;
        if (zip_has(z, e->name)) continue;
        Jar *j = &jars.data[e->jar];
        uint8_t *lh = j->data + e->offset;
        uint8_t *d = lh + 30 + le16(lh + 26) + le16(lh + 28);
        zip_add_raw(z, e->name, d, e->csize, e->crc, e->csize, e->size, e->method);
    }
}

// ---------------- registry ----------------

static Class **classes;
static int nclasses, ccap;
static int *chash;
static int chcap;

Class *find_class(const char *name) {
    if (!chcap) return NULL;
    uint32_t h = hstr(name) & (chcap - 1);
    while (chash[h] >= 0) {
        if (!strcmp(classes[chash[h]]->name, name)) return classes[chash[h]];
        h = (h + 1) & (chcap - 1);
    }
    return NULL;
}

static void chash_insert(int i) {
    uint32_t h = hstr(classes[i]->name) & (chcap - 1);
    while (chash[h] >= 0) h = (h + 1) & (chcap - 1);
    chash[h] = i;
}

Class *new_class(const char *jname) {
    Class *c = xcalloc(1, sizeof(Class));
    c->name = xstrdup(jname);
    const char *s = strrchr(jname, '/');
    s = s ? s + 1 : jname;
    char *cs = xstrdup(s);
    char *d = strrchr(cs, '$');
    if (d && isdigit((unsigned char)d[1])) *d = 0; // Func$2 -> Func
    else if (d) cs = d + 1;                        // Outer$Inner -> Inner
    c->csname = cs;
    c->java = !strncmp(jname, "java/", 5);
    if (nclasses == ccap) {
        ccap = ccap ? ccap * 2 : 256;
        classes = xrealloc(classes, ccap * sizeof(Class *));
    }
    classes[nclasses++] = c;
    if (nclasses * 2 >= chcap) {
        chcap = chcap ? chcap * 2 : 512;
        free(chash);
        chash = xmalloc(chcap * sizeof(int));
        for (int i = 0; i < chcap; i++) chash[i] = -1;
        for (int i = 0; i < nclasses; i++) chash_insert(i);
    } else chash_insert(nclasses - 1);
    return c;
}

// ---------------- class file parsing ----------------

typedef struct {
    const uint8_t *p, *end;
    const uint8_t **cp; // entry pointers
    int ncp;
} Reader;

static int r1(Reader *r) {
    if (r->p >= r->end) fatal("truncated class file");
    return *r->p++;
}
static int r2(Reader *r) {
    int a = r1(r);
    return a << 8 | r1(r);
}
static uint32_t r4(Reader *r) {
    uint32_t a = r2(r);
    return a << 16 | r2(r);
}

static char *cp_str(Reader *r, int i) {
    const uint8_t *e = r->cp[i];
    if (!e || e[0] != 1) return "";
    int n = e[1] << 8 | e[2];
    return xstrndup((const char *)e + 3, n);
}
static char *cp_classname(Reader *r, int i) {
    const uint8_t *e = r->cp[i];
    if (!e || e[0] != 7) return NULL;
    return cp_str(r, e[1] << 8 | e[2]);
}

// ---- signatures ----

typedef struct {
    const char *s;
    StrVec *ctp;   // class type parameters
    StrVec *mtp;   // method type parameters
} Sig;

static Type *sig_type(Sig *g);

static Class *class_ref(const char *jname) {
    Class *c = find_class(jname);
    if (!c) {
        c = new_class(jname);
        c->from_lib = true;
    }
    return c;
}

static void unsigned_view(Class *c, Method *m);

static Type *sig_class(Sig *g) {
    // after 'L'
    const char *s = g->s;
    const char *e = s;
    while (*e && *e != ';' && *e != '<' && *e != '.') e++;
    char *name = xstrndup(s, e - s);
    g->s = e;
    TypeVec args = {0};
    for (;;) {
        if (*g->s == '<') {
            g->s++;
            args.len = 0;
            while (*g->s != '>') {
                if (*g->s == '*') {
                    g->s++;
                    vpush(args, ty_object);
                } else {
                    if (*g->s == '+' || *g->s == '-') g->s++;
                    vpush(args, sig_type(g));
                }
            }
            g->s++;
        }
        if (*g->s == '.') { // inner class
            g->s++;
            const char *s2 = g->s;
            while (*g->s && *g->s != ';' && *g->s != '<' && *g->s != '.') g->s++;
            name = fmt("%s$%.*s", name, (int)(g->s - s2), s2);
            args.len = 0;
            continue;
        }
        break;
    }
    if (*g->s == ';') g->s++;
    if (!strcmp(name, "java/lang/Object")) return ty_object;
    if (!strcmp(name, "java/lang/String")) return ty_string;
    Class *c = class_ref(name);
    // runtime enums (StringSplitOptions) must be known as enums before use
    if (!strncmp(name, "System/", 7) && !c->loaded) load_members(c);
    return class_type(c, args.data, args.len);
}

static Type *sig_type(Sig *g) {
    char c = *g->s++;
    switch (c) {
    case 'Z': return ty_bool;
    case 'B': return ty_sbyte;
    case 'C': return ty_char;
    case 'S': return ty_short;
    case 'I': return ty_int;
    case 'J': return ty_long;
    case 'F': return ty_float;
    case 'D': return ty_double;
    case 'V': return ty_void;
    case '[': return array_of(sig_type(g));
    case 'L': return sig_class(g);
    case 'T': {
        const char *e = strchr(g->s, ';');
        char *name = xstrndup(g->s, e - g->s);
        g->s = e + 1;
        return tvar(name, NULL);
    }
    }
    fatal("bad signature character '%c'", c);
}

// <T:Ljava/lang/Object;U::Ljava/lang/Comparable<TU;>;>
static void sig_tparams(Sig *g, StrVec *names, Type ***bounds) {
    if (*g->s != '<') return;
    g->s++;
    TypeVec b = {0};
    while (*g->s != '>') {
        const char *c = strchr(g->s, ':');
        vpush(*names, xstrndup(g->s, c - g->s));
        g->s = c;
        Type *bound = NULL;
        while (*g->s == ':') {
            g->s++;
            if (*g->s == ':' || *g->s == '>') continue;
            Type *t = sig_type(g);
            if (!bound && t != ty_object) bound = t;
        }
        vpush(b, bound);
    }
    g->s++;
    *bounds = b.data;
}

// Type variables are resolved by name later (subst), so the bounds only
// matter for erasure: fix up T_TVAR bounds from the parameter lists.
static Type *fix_tvars(Type *t, StrVec *n1, Type **b1, StrVec *n2, Type **b2) {
    if (!t) return t;
    if (t->kind == T_TVAR) {
        for (int i = 0; n2 && i < n2->len; i++)
            if (!strcmp(n2->data[i], t->tvname)) return tvar(t->tvname, b2 ? b2[i] : NULL);
        for (int i = 0; n1 && i < n1->len; i++)
            if (!strcmp(n1->data[i], t->tvname)) return tvar(t->tvname, b1 ? b1[i] : NULL);
        return t;
    }
    if (t->kind == T_ARRAY) {
        Type *e = fix_tvars(t->elem, n1, b1, n2, b2);
        return e == t->elem ? t : array_of(e);
    }
    if (t->kind == T_CLASS && t->nargs) {
        Type **a = xmalloc(t->nargs * sizeof(Type *));
        for (int i = 0; i < t->nargs; i++) a[i] = fix_tvars(t->args[i], n1, b1, n2, b2);
        return class_type(t->cls, a, t->nargs);
    }
    return t;
}

void parse_signature_class(Class *c, const char *sig) {
    Sig g = {sig, &c->tparams, NULL};
    c->tparams.len = 0;
    sig_tparams(&g, &c->tparams, &c->tbounds);
    c->super = sig_type(&g);
    c->ifaces.len = 0;
    while (*g.s) vpush(c->ifaces, sig_type(&g));
}

static char *capitalize(const char *s) {
    char *r = xstrdup(s);
    r[0] = toupper((unsigned char)r[0]);
    return r;
}

// The C# name of a library member: Foo$2 -> Foo; java.* names capitalized.
static char *cs_member_name(Class *c, const char *jname) {
    char *n = xstrdup(jname);
    char *d = strchr(n, '$');
    if (d && d != n) *d = 0;
    if (c->java) {
        if (!strcmp(n, "hashCode")) return "GetHashCode";
        n = capitalize(n);
    }
    return n;
}

static void parse_class_file(Class *c, const uint8_t *data, size_t len) {
    Reader r = {data, data + len};
    if (r4(&r) != 0xCAFEBABE) fatal("%s: not a class file", c->name);
    r2(&r);
    r2(&r);
    int n = r2(&r);
    r.cp = xcalloc(n, sizeof(uint8_t *));
    r.ncp = n;
    for (int i = 1; i < n; i++) {
        r.cp[i] = r.p;
        int tag = r1(&r);
        switch (tag) {
        case 1: r.p += r2(&r); break;
        case 3: case 4: r.p += 4; break;
        case 5: case 6: r.p += 8; i++; break;
        case 7: case 8: case 16: case 19: case 20: r.p += 2; break;
        case 9: case 10: case 11: case 12: case 17: case 18: r.p += 4; break;
        case 15: r.p += 3; break;
        default: fatal("%s: bad constant pool tag %d", c->name, tag);
        }
    }
    int access = r2(&r);
    r2(&r); // this
    int super = r2(&r);
    if (access & 0x0200) c->flags |= C_INTERFACE;
    if (access & 0x0400) c->flags |= C_ABSTRACT;
    if (access & 0x0010) c->flags |= C_SEALED;
    char *sname = super ? cp_classname(&r, super) : NULL;
    if (sname) {
        Class *sc = class_ref(sname);
        c->super = !strcmp(sname, "java/lang/Object") ? ty_object : class_type(sc, NULL, 0);
        if (!strcmp(sname, "System/Enum")) c->flags |= C_ENUM; // a C# enum written in Java
    }
    int ni = r2(&r);
    for (int i = 0; i < ni; i++) {
        char *in = cp_classname(&r, r2(&r));
        vpush(c->ifaces, class_type(class_ref(in), NULL, 0));
    }
    // fields
    typedef struct { int access; char *name, *desc, *sig; int cv; } RawMember;
    VEC(RawMember) fields = {0}, methods = {0};
    for (int pass = 0; pass < 2; pass++) {
        int cnt = r2(&r);
        for (int i = 0; i < cnt; i++) {
            RawMember m = {0};
            m.access = r2(&r);
            m.name = cp_str(&r, r2(&r));
            m.desc = cp_str(&r, r2(&r));
            int na = r2(&r);
            for (int a = 0; a < na; a++) {
                char *an = cp_str(&r, r2(&r));
                uint32_t al = r4(&r);
                const uint8_t *ap = r.p;
                if (!strcmp(an, "Signature")) m.sig = cp_str(&r, ap[0] << 8 | ap[1]);
                else if (!strcmp(an, "ConstantValue")) m.cv = ap[0] << 8 | ap[1];
                r.p += al;
            }
            if (pass == 0) vpush(fields, m);
            else vpush(methods, m);
        }
    }
    int na = r2(&r);
    for (int a = 0; a < na; a++) {
        char *an = cp_str(&r, r2(&r));
        uint32_t al = r4(&r);
        const uint8_t *ap = r.p;
        if (!strcmp(an, "Signature")) parse_signature_class(c, cp_str(&r, ap[0] << 8 | ap[1]));
        r.p += al;
    }
    if (!strcmp(c->name, "System/Linq/Enumerable") || strstr(c->csname, "Extensions"))
        c->flags |= C_EXTENSIONS;
    if (c->tparams.len && c->tbounds)
        for (int i = 0; i < c->tparams.len; i++) (void)0;
    for (int i = 0; i < fields.len; i++) {
        RawMember *m = &fields.data[i];
        if (m->access & 0x1002) continue; // private, synthetic
        if (!(m->access & 0x0005)) continue;
        Field *f = xcalloc(1, sizeof(Field));
        f->jname = m->name;
        f->name = c->java ? m->name : cs_member_name(c, m->name);
        f->owner = c;
        f->is_static = m->access & 0x0008;
        f->readonly = m->access & 0x0010;
        Sig g = {m->sig ? m->sig : m->desc};
        f->type = fix_tvars(sig_type(&g), &c->tparams, c->tbounds, NULL, NULL);
        if ((c->flags & C_ENUM) && f->is_static && !strcmp(m->desc, "I")) f->type = class_type(c, NULL, 0);
        if (m->cv && f->is_static) {
            const uint8_t *e = r.cp[m->cv];
            f->is_const = true;
            switch (e[0]) {
            case 3: f->cv_kind = 1; f->cv_int = (int32_t)(e[1] << 24 | e[2] << 16 | e[3] << 8 | e[4]); break;
            case 5: {
                uint64_t v = 0;
                for (int k = 0; k < 8; k++) v = v << 8 | e[1 + k];
                f->cv_kind = 1;
                f->cv_int = (int64_t)v;
                break;
            }
            case 4: {
                uint32_t v = e[1] << 24 | e[2] << 16 | e[3] << 8 | e[4];
                float fl;
                memcpy(&fl, &v, 4);
                f->cv_kind = 2;
                f->cv_dbl = fl;
                break;
            }
            case 6: {
                uint64_t v = 0;
                for (int k = 0; k < 8; k++) v = v << 8 | e[1 + k];
                memcpy(&f->cv_dbl, &v, 8);
                f->cv_kind = 2;
                break;
            }
            case 8: f->cv_kind = 3; f->cv_str = cp_str(&r, e[1] << 8 | e[2]); break;
            default: f->is_const = false;
            }
        }
        vpush(c->fields, f);
    }
    for (int i = 0; i < methods.len; i++) {
        RawMember *m = &methods.data[i];
        if (m->access & 0x1042) continue; // private, synthetic, bridge
        if (!(m->access & 0x0005)) continue;
        if (!strcmp(m->name, "<clinit>")) continue;
        Method *me = xcalloc(1, sizeof(Method));
        me->owner = c;
        me->jname = m->name;
        me->is_ctor = !strcmp(m->name, "<init>");
        me->name = me->is_ctor ? m->name : cs_member_name(c, m->name);
        me->is_static = m->access & 0x0008;
        me->is_abstract = m->access & 0x0400;
        me->varargs = m->access & 0x0080;
        me->is_virtual = !me->is_static && !me->is_ctor && !(m->access & 0x0010);
        me->desc = m->desc;
        me->ext = (c->flags & C_EXTENSIONS) && me->is_static;
        Sig g = {m->sig ? m->sig : m->desc};
        sig_tparams(&g, &me->tparams, &me->tbounds);
        if (*g.s != '(') { // bad signature: use the descriptor
            g.s = m->desc;
            me->tparams.len = 0;
        }
        g.s++;
        TypeVec ps = {0};
        while (*g.s != ')') vpush(ps, fix_tvars(sig_type(&g), &c->tparams, c->tbounds, &me->tparams, me->tbounds));
        g.s++;
        me->ret = fix_tvars(sig_type(&g), &c->tparams, c->tbounds, &me->tparams, me->tbounds);
        me->params = ps.data;
        me->nparams = ps.len;
        unsigned_view(c, me);
        // inner (non-static) class constructors take the outer instance: skip those
        vpush(c->methods, me);
    }
    // fix class type parameter bounds in the super types
    if (c->super) c->super = fix_tvars(c->super, &c->tparams, c->tbounds, NULL, NULL);
    for (int i = 0; i < c->ifaces.len; i++)
        c->ifaces.data[i] = fix_tvars(c->ifaces.data[i], &c->tparams, c->tbounds, NULL, NULL);
}

// System/UInt32 and UInt64 hold uint and ulong values in int and long
static Type *unsigned_of(Class *c, Type *t) {
    if (t->kind == T_ARRAY) {
        Type *e = unsigned_of(c, t->elem);
        return e == t->elem ? t : array_of(e);
    }
    if (!strcmp(c->name, "System/UInt32") && t == ty_int) return ty_uint;
    if (!strcmp(c->name, "System/UInt64") && t == ty_long) return ty_ulong;
    return t;
}

static void unsigned_view(Class *c, Method *m) {
    if (strncmp(c->name, "System/UInt", 11)) return;
    for (int i = 0; i < m->nparams; i++) m->params[i] = unsigned_of(c, m->params[i]);
    if (!strcmp(m->name, "Parse") || !strcmp(m->name, "GetValueOrDefault")) m->ret = unsigned_of(c, m->ret);
}

void load_members(Class *c) {
    if (c->loaded) return;
    c->loaded = true;
    if (!c->from_lib) return;
    size_t len;
    uint8_t *d = jar_read(c->name, &len, NULL);
    if (!d) return;
    parse_class_file(c, d, len);
    free(d);
}

Class *lookup_class_jvm(const char *jname) {
    Class *c = find_class(jname);
    if (c) {
        if (c->from_lib && !c->loaded) {
            // class_ref may have made a placeholder for a missing class
            char *n = fmt("%s.class", jname);
            bool ok = entry_find(n) != NULL;
            free(n);
            if (!ok) return NULL;
            load_members(c);
        }
        return c;
    }
    char *n = fmt("%s.class", jname);
    bool ok = entry_find(n) != NULL;
    free(n);
    if (!ok) return NULL;
    c = new_class(jname);
    c->from_lib = true;
    load_members(c);
    return c;
}
