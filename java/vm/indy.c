// invokedynamic: the bootstrap methods javac uses, implemented in the VM.
//
//   StringConcatFactory.makeConcatWithConstants / makeConcat   "a" + b
//   LambdaMetafactory.metafactory / altMetafactory             lambdas, method references
//   ObjectMethods.bootstrap                                    record toString, hashCode, equals
//   SwitchBootstraps.typeSwitch / enumSwitch                   pattern matching switch
//
// A call site is resolved once, from the bootstrap method's static arguments,
// and then runs natively each time; no MethodHandle objects are made.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "jvm.h"

enum { CS_CONCAT, CS_LAMBDA, CS_TOSTRING, CS_HASHCODE, CS_EQUALS, CS_TYPESWITCH, CS_ENUMSWITCH };

typedef struct LambdaInfo {
    int kind;        // REF_invokeStatic...
    Method *impl;    // the implementation
    int ncap;        // captured values
    char *cap_types; // their descriptor characters
} LambdaInfo;

struct CallSite {
    int kind;
    int nargs, arg_slots;
    char *arg_types; // descriptor characters of the arguments ('L' for references and arrays)
    char ret;
    // concatenation: the recipe (\1 an argument, \2 a constant) and the constants
    uint16_t *recipe;
    int recipe_len;
    Object **constants;
    int nconst;
    // lambdas
    Class *lambda_cls;
    Object *singleton; // the object, when nothing is captured
    // records
    Class *rec;
    Field **getters;
    Object **names;
    int ncomp;
    // switches: Class mirrors, Strings or Integers (int_labels)
    Object **labels;
    int32_t *int_labels;
    char *label_kinds; // 'C' class, 'S' string, 'I' integer, 'P' primitive type (int_labels: its letter)
    int nlabels;
    struct CallSite *next;
};

static CallSite *sites;

void indy_mark_roots(void (*mark)(Object *)) {
    for (CallSite *cs = sites; cs; cs = cs->next) {
        for (int i = 0; i < cs->nconst; i++) mark(cs->constants[i]);
        mark(cs->singleton);
        for (int i = 0; i < cs->ncomp; i++) mark(cs->names[i]);
        for (int i = 0; i < cs->nlabels; i++) mark(cs->labels[i]);
    }
}

// The parameter types of a method descriptor, one character each.
static int param_types(const char *desc, char *out, int max) {
    int n = 0;
    const char *p = desc + 1;
    while (*p && *p != ')') {
        char t = *p;
        if (t == '[') {
            while (*p == '[') p++;
            t = 'L';
        }
        if (*p == 'L') {
            p = strchr(p, ';');
            t = 'L';
        }
        p++;
        if (n < max) out[n] = t;
        n++;
    }
    return n;
}

static char ret_type(const char *desc) {
    char t = strchr(desc, ')')[1];
    return t == '[' ? 'L' : t;
}

static bool wide(char t) {
    return t == 'J' || t == 'D';
}

// The class or member a MethodHandle constant refers to.
static void handle_ref(Class *c, int mh, int *kind, const char **cls, const char **name, const char **desc) {
    CPEntry *e = &c->cp[mh];
    *kind = e->a;
    CPEntry *ref = &c->cp[e->b];
    *cls = c->cp[c->cp[ref->a].a].v.utf8;
    CPEntry *nat = &c->cp[ref->b];
    *name = c->cp[nat->a].v.utf8;
    *desc = c->cp[nat->b].v.utf8;
}

static Object *static_arg_string(Class *c, int i) {
    if (c->cp[i].tag != CONST_String) fatal("%s: bootstrap argument %d is not a string", c->name, i);
    return cp_string(c, i);
}

void add_class(Class *c);

static Class *make_lambda_class(Class *caller, CallSite *cs, Class *iface, int ndescs, const char **descs,
                                const char *sam, LambdaInfo *info, Class **markers, int nmarkers) {
    static int counter;
    char name[256];
    snprintf(name, sizeof name, "%s$$Lambda/0x%08x", caller->name, 0x1000 + counter++ * 0x28);
    Class *lc = xcalloc(1, sizeof(Class));
    lc->name = sym(name);
    lc->super = vm.c_object;
    lc->ninterfaces = 1 + nmarkers;
    lc->interfaces = xcalloc(lc->ninterfaces, sizeof(Class *));
    lc->interfaces[0] = iface;
    for (int i = 0; i < nmarkers; i++) lc->interfaces[1 + i] = markers[i];
    lc->access = ACC_PUBLIC | ACC_FINAL | ACC_SYNTHETIC;
    lc->instance_slots = cs->nargs;
    lc->statics = xcalloc(1, sizeof(Slot));
    lc->nmethods = ndescs;
    lc->methods = xcalloc(ndescs, sizeof(Method));
    for (int i = 0; i < ndescs; i++) {
        Method *m = &lc->methods[i];
        m->cls = lc;
        m->name = sym(sam);
        m->desc = sym(descs[i]);
        m->access = ACC_PUBLIC;
        m->arg_slots = slot_count(m->desc) + 1;
        m->ret = ret_type(m->desc);
        m->lambda = info;
    }
    lc->state = CLASS_INITIALIZED;
    add_class(lc);
    return lc;
}

CallSite *indy_resolve(Class *c, int index) {
    CPEntry *e = &c->cp[index];
    if (e->resolved) return e->v.site;
    if (e->a >= c->nbsms) fatal("%s: bad bootstrap method index", c->name);
    BootstrapMethod *bsm = &c->bsms[e->a];
    const char *iname = c->cp[c->cp[e->b].a].v.utf8, *idesc = c->cp[c->cp[e->b].b].v.utf8;
    int kind;
    const char *bcls, *bname, *bdesc;
    handle_ref(c, bsm->method, &kind, &bcls, &bname, &bdesc);
    CallSite *cs = xcalloc(1, sizeof(CallSite));
    cs->nargs = param_types(idesc, 0, 0);
    cs->arg_types = xcalloc(cs->nargs + 1, 1);
    param_types(idesc, cs->arg_types, cs->nargs);
    cs->arg_slots = slot_count(idesc);
    cs->ret = ret_type(idesc);

    if (!strcmp(bcls, "java/lang/invoke/StringConcatFactory")) {
        cs->kind = CS_CONCAT;
        if (!strcmp(bname, "makeConcatWithConstants")) {
            Object *recipe = static_arg_string(c, bsm->args[0]);
            int32_t n;
            uint16_t *chars = string_chars(recipe, &n);
            cs->recipe = xmalloc((n ? n : 1) * 2);
            memcpy(cs->recipe, chars, n * 2);
            cs->recipe_len = n;
            cs->nconst = bsm->nargs - 1;
            cs->constants = xcalloc(cs->nconst + 1, sizeof(Object *));
            for (int i = 0; i < cs->nconst; i++) {
                CPEntry *a = &c->cp[bsm->args[1 + i]];
                Slot v;
                switch (a->tag) {
                case CONST_String: cs->constants[i] = cp_string(c, bsm->args[1 + i]); break;
                case CONST_Integer: v.i = a->v.i, cs->constants[i] = to_jstring('I', v); break;
                case CONST_Long: v.j = a->v.j, cs->constants[i] = to_jstring('J', v); break;
                case CONST_Float: v.f = a->v.f, cs->constants[i] = to_jstring('F', v); break;
                case CONST_Double: v.d = a->v.d, cs->constants[i] = to_jstring('D', v); break;
                default: fatal("unsupported string concatenation constant");
                }
            }
        } else { // makeConcat: the arguments one after another
            cs->recipe_len = cs->nargs;
            cs->recipe = xmalloc((cs->nargs ? cs->nargs : 1) * 2);
            for (int i = 0; i < cs->nargs; i++) cs->recipe[i] = 1;
        }
    } else if (!strcmp(bcls, "java/lang/invoke/LambdaMetafactory")) {
        cs->kind = CS_LAMBDA;
        const char *sam_desc = c->cp[c->cp[bsm->args[0]].a].v.utf8;
        int ikind;
        const char *icls, *imname, *imdesc;
        handle_ref(c, bsm->args[1], &ikind, &icls, &imname, &imdesc);
        Class *impl_cls = load_class(icls);
        if (!impl_cls) return 0;
        Method *impl = resolve_method(impl_cls, imname, imdesc);
        if (!impl) {
            throw_fmt("java/lang/NoSuchMethodError", "%s.%s%s", icls, imname, imdesc);
            return 0;
        }
        const char *iface_name = strchr(idesc, ')') + 2; // L...;
        char *iname_buf = strdup(iface_name);
        iname_buf[strlen(iname_buf) - 1] = 0;
        Class *iface = load_class(iname_buf);
        free(iname_buf);
        if (!iface) return 0;
        const char *descs[16];
        int ndescs = 0;
        descs[ndescs++] = sam_desc;
        Class *markers[8];
        int nmarkers = 0;
        if (!strcmp(bname, "altMetafactory")) {
            int a = 3;
            int flags = c->cp[bsm->args[a++]].v.i;
            if (flags & 2) { // FLAG_MARKERS
                int n = c->cp[bsm->args[a++]].v.i;
                for (int i = 0; i < n; i++) {
                    Class *k = cp_class(c, bsm->args[a++]);
                    if (k && nmarkers < 8) markers[nmarkers++] = k;
                }
            }
            if (flags & 4) { // FLAG_BRIDGES
                int n = c->cp[bsm->args[a++]].v.i;
                for (int i = 0; i < n; i++) {
                    const char *d = c->cp[c->cp[bsm->args[a++]].a].v.utf8;
                    if (ndescs < 16) descs[ndescs++] = d;
                }
            }
        }
        LambdaInfo *info = xcalloc(1, sizeof(LambdaInfo));
        info->kind = ikind;
        info->impl = impl;
        info->ncap = cs->nargs;
        info->cap_types = cs->arg_types;
        cs->lambda_cls = make_lambda_class(c, cs, iface, ndescs, descs, iname, info, markers, nmarkers);
    } else if (!strcmp(bcls, "java/lang/runtime/ObjectMethods")) {
        cs->kind = !strcmp(iname, "toString") ? CS_TOSTRING : !strcmp(iname, "hashCode") ? CS_HASHCODE : CS_EQUALS;
        cs->rec = cp_class(c, bsm->args[0]);
        if (!cs->rec) return 0;
        cs->ncomp = bsm->nargs - 2;
        cs->getters = xcalloc(cs->ncomp + 1, sizeof(Field *));
        cs->names = xcalloc(cs->ncomp + 1, sizeof(Object *));
        for (int i = 0; i < cs->ncomp; i++) {
            int k;
            const char *fc, *fname, *fdesc;
            handle_ref(c, bsm->args[2 + i], &k, &fc, &fname, &fdesc);
            cs->getters[i] = find_field(cs->rec, sym(fname), sym(fdesc));
            if (!cs->getters[i]) fatal("record %s has no field %s", cs->rec->name, fname);
            cs->names[i] = new_string(fname);
        }
    } else if (!strcmp(bcls, "java/lang/runtime/SwitchBootstraps")) {
        cs->kind = !strcmp(bname, "enumSwitch") ? CS_ENUMSWITCH : CS_TYPESWITCH;
        cs->nlabels = bsm->nargs;
        cs->labels = xcalloc(cs->nlabels + 1, sizeof(Object *));
        cs->int_labels = xcalloc(cs->nlabels + 1, sizeof(int32_t));
        cs->label_kinds = xcalloc(cs->nlabels + 1, 1);
        for (int i = 0; i < cs->nlabels; i++) {
            CPEntry *a = &c->cp[bsm->args[i]];
            switch (a->tag) {
            case CONST_Class: {
                Class *k = cp_class(c, bsm->args[i]);
                if (!k) return 0;
                cs->labels[i] = class_mirror(k);
                cs->label_kinds[i] = 'C';
                break;
            }
            case CONST_String:
                cs->labels[i] = cp_string(c, bsm->args[i]);
                cs->label_kinds[i] = 'S';
                break;
            case CONST_Integer:
                cs->int_labels[i] = a->v.i;
                cs->label_kinds[i] = 'I';
                break;
            case CONST_Dynamic: {
                // javac 23 and later: a primitive type label (a record
                // component of type double, say), ConstantBootstraps.primitiveClass
                int kind;
                const char *ccls, *cname, *cdesc;
                if (a->a >= c->nbsms) fatal("%s: bad bootstrap method index", c->name);
                handle_ref(c, c->bsms[a->a].method, &kind, &ccls, &cname, &cdesc);
                const char *type = c->cp[c->cp[a->b].a].v.utf8;
                if (!strcmp(ccls, "java/lang/invoke/ConstantBootstraps") && !strcmp(cname, "primitiveClass") &&
                    strlen(type) == 1 && strchr("ZBCSIJFD", type[0])) {
                    cs->labels[i] = class_mirror(primitive_class(type[0]));
                    cs->int_labels[i] = type[0];
                    cs->label_kinds[i] = 'P';
                    break;
                }
                throw_fmt("java/lang/UnsupportedOperationException", "switch label from %s.%s", ccls, cname);
                return 0;
            }
            default:
                throw_fmt("java/lang/UnsupportedOperationException", "switch label of constant type %d", a->tag);
                return 0;
            }
        }
    } else {
        throw_fmt("java/lang/BootstrapMethodError", "unsupported bootstrap method %s.%s", bcls, bname);
        return 0;
    }
    if (vm.exc) return 0;
    cs->next = sites;
    sites = cs;
    e->v.site = cs;
    e->resolved = 1;
    return cs;
}

// --- running call sites ---

typedef struct {
    uint16_t *c;
    size_t n, cap;
} Buf;

static void buf_add(Buf *b, const uint16_t *c, size_t n) {
    if (b->n + n > b->cap) {
        b->cap = (b->n + n) * 2 + 16;
        b->c = xrealloc(b->c, b->cap * 2);
    }
    memcpy(b->c + b->n, c, n * 2);
    b->n += n;
}

static bool buf_add_string(Buf *b, Object *s) {
    if (!s) return false;
    int32_t n;
    uint16_t *c = string_chars(s, &n);
    buf_add(b, c, n);
    return true;
}

static bool buf_add_ascii(Buf *b, const char *s) {
    for (; *s; s++) {
        uint16_t c = (uint8_t)*s;
        buf_add(b, &c, 1);
    }
    return true;
}

// Fills Slot-per-argument positions: the stack positions of each argument.
static Slot *arg_at(CallSite *cs, Slot *args, int i) {
    Slot *p = args;
    for (int k = 0; k < i; k++) p += wide(cs->arg_types[k]) ? 2 : 1;
    return p;
}

static int32_t hash_of(char t, Slot v) {
    switch (t) {
    case 'Z': return v.i ? 1231 : 1237;
    case 'J': return (int32_t)(v.j ^ ((uint64_t)v.j >> 32));
    case 'F': {
        float f = v.f;
        if (f != f) return 0x7fc00000;
        int32_t b;
        memcpy(&b, &f, 4);
        return b;
    }
    case 'D': {
        double d = v.d;
        int64_t b;
        if (d != d) b = 0x7ff8000000000000LL;
        else memcpy(&b, &d, 8);
        return (int32_t)(b ^ ((uint64_t)b >> 32));
    }
    case 'L': {
        if (!v.l) return 0;
        Slot a[1] = {{.l = v.l}};
        return call_virtual("hashCode", "()I", a).i;
    }
    default: return v.i;
    }
}

static bool equal_values(char t, Slot a, Slot b) {
    switch (t) {
    case 'J': return a.j == b.j;
    case 'F': return a.f == b.f ? (a.f != 0 || (1 / a.f > 0) == (1 / b.f > 0)) : (a.f != a.f && b.f != b.f);
    case 'D': return a.d == b.d ? (a.d != 0 || (1 / a.d > 0) == (1 / b.d > 0)) : (a.d != a.d && b.d != b.d);
    case 'L': {
        if (a.l == b.l) return true;
        if (!a.l || !b.l) return false;
        Slot x[2] = {{.l = a.l}, {.l = b.l}};
        return call_virtual("equals", "(Ljava/lang/Object;)Z", x).i != 0;
    }
    default: return a.i == b.i;
    }
}

static char field_type(Field *f) {
    return f->desc[0] == '[' ? 'L' : f->desc[0];
}

static int32_t box_int(Object *o, bool *ok) {
    char t = box_type(o->cls);
    *ok = t == 'I' || t == 'S' || t == 'B' || t == 'C';
    return *ok ? unbox(o, 'I').i : 0;
}

bool indy_invoke(CallSite *cs, Slot **spp) {
    Slot *args = *spp - cs->arg_slots;
    Slot r = {.raw = 0};
    switch (cs->kind) {
    case CS_CONCAT: {
        Buf b = {0, 0, 0};
        int ai = 0, ci = 0;
        bool ok = true;
        for (int i = 0; i < cs->recipe_len && ok; i++) {
            uint16_t ch = cs->recipe[i];
            if (ch == 1) {
                Object *s = to_jstring(cs->arg_types[ai], *arg_at(cs, args, ai));
                ai++;
                ok = buf_add_string(&b, s);
            } else if (ch == 2) {
                ok = buf_add_string(&b, cs->constants[ci++]);
            } else {
                buf_add(&b, &ch, 1);
            }
        }
        if (ok) r.l = new_string_utf16(b.c, (int32_t)b.n);
        free(b.c);
        break;
    }
    case CS_LAMBDA: {
        if (!cs->nargs && cs->singleton) {
            r.l = cs->singleton;
            break;
        }
        Object *o = alloc_object(cs->lambda_cls);
        if (!o) break;
        for (int i = 0; i < cs->nargs; i++) FIELDS(o)[i] = *arg_at(cs, args, i);
        if (!cs->nargs) cs->singleton = o;
        r.l = o;
        break;
    }
    case CS_TOSTRING: {
        Object *o = args[0].l;
        Buf b = {0, 0, 0};
        buf_add_ascii(&b, simple_name(cs->rec));
        buf_add_ascii(&b, "[");
        bool ok = true;
        for (int i = 0; i < cs->ncomp && ok; i++) {
            if (i) buf_add_ascii(&b, ", ");
            buf_add_string(&b, cs->names[i]);
            buf_add_ascii(&b, "=");
            Field *f = cs->getters[i];
            ok = buf_add_string(&b, to_jstring(field_type(f), FIELDS(o)[f->slot]));
        }
        buf_add_ascii(&b, "]");
        if (ok) r.l = new_string_utf16(b.c, (int32_t)b.n);
        free(b.c);
        break;
    }
    case CS_HASHCODE: {
        Object *o = args[0].l;
        int32_t h = 0;
        for (int i = 0; i < cs->ncomp && !vm.exc; i++) {
            Field *f = cs->getters[i];
            h = (int32_t)(31u * (uint32_t)h + (uint32_t)hash_of(field_type(f), FIELDS(o)[f->slot]));
        }
        r.i = h;
        break;
    }
    case CS_EQUALS: {
        Object *a = args[0].l, *b = args[1].l;
        bool eq = b && b->cls == a->cls;
        for (int i = 0; eq && i < cs->ncomp && !vm.exc; i++) {
            Field *f = cs->getters[i];
            eq = equal_values(field_type(f), FIELDS(a)[f->slot], FIELDS(b)[f->slot]);
        }
        r.i = eq;
        break;
    }
    case CS_TYPESWITCH:
    case CS_ENUMSWITCH: {
        char sel = cs->arg_types[0];
        if (sel != 'L') {
            // a primitive selector (javac 23 and later, for record components
            // of primitive type): a primitive label matches its own type
            int32_t restart = args[wide(sel) ? 2 : 1].i;
            r.i = cs->nlabels;
            for (int i = restart < 0 ? 0 : restart; i < cs->nlabels; i++)
                if (cs->label_kinds[i] == 'P' && cs->int_labels[i] == sel) {
                    r.i = i;
                    break;
                }
            break;
        }
        Object *t = args[0].l;
        int32_t restart = args[1].i;
        if (!t) {
            r.i = -1;
            break;
        }
        r.i = cs->nlabels;
        Object *name = 0;
        if (cs->kind == CS_ENUMSWITCH) name = FIELDS(t)[vm.f_enum_name].l;
        for (int i = restart < 0 ? 0 : restart; i < cs->nlabels; i++) {
            bool match = false, ok;
            switch (cs->label_kinds[i]) {
            case 'C': match = instance_of(t, mirror_class(cs->labels[i])); break;
            case 'S':
                match = cs->kind == CS_ENUMSWITCH ? string_equals(name, cs->labels[i])
                                                  : t->cls == vm.c_string && string_equals(t, cs->labels[i]);
                break;
            case 'I': match = box_int(t, &ok) == cs->int_labels[i] && ok; break;
            }
            if (match) {
                r.i = i;
                break;
            }
        }
        break;
    }
    }
    if (vm.exc) return false;
    *spp = args;
    **spp = r;
    *spp += cs->ret == 'V' ? 0 : wide(cs->ret) ? 2 : 1;
    return true;
}

// --- running a lambda's method ---

// Converts v of type `from` to type `to` the way a method handle adapts
// arguments: boxing, unboxing and primitive widening.
static bool adapt(char from, char to, Slot v, Slot *out) {
    if (from == to) {
        *out = v;
        return true;
    }
    if (from != 'L' && to == 'L') {
        out->l = box(from, v);
        return !vm.exc;
    }
    if (from == 'L') {
        *out = unbox(v.l, to);
        return !vm.exc;
    }
    // primitive widening
    int64_t iv = 0;
    double dv = 0;
    bool fl = false;
    switch (from) {
    case 'J': iv = v.j; break;
    case 'F':
        dv = v.f;
        fl = true;
        break;
    case 'D':
        dv = v.d;
        fl = true;
        break;
    default: iv = v.i;
    }
    switch (to) {
    case 'J': out->j = fl ? (int64_t)dv : iv; break;
    case 'F': out->f = fl ? (float)dv : (float)iv; break;
    case 'D': out->d = fl ? dv : (double)iv; break;
    case 'I': out->i = (int32_t)iv; break;
    case 'S': out->i = (int16_t)iv; break;
    case 'B': out->i = (int8_t)iv; break;
    case 'C': out->i = (uint16_t)iv; break;
    case 'Z': out->i = iv != 0; break;
    default: *out = v;
    }
    return true;
}

void lambda_invoke(Method *m, Slot *args, Slot *ret) {
    LambdaInfo *info = m->lambda;
    Method *impl = info->impl;
    Object *self = args[0].l;
    char sam_types[64], impl_types[64];
    int nsam = param_types(m->desc, sam_types, 64);
    int nimpl = param_types(impl->desc, impl_types, 63);
    // the implementation's parameters, with the receiver first when it has one
    bool has_recv = !(impl->access & ACC_STATIC) && info->kind != REF_newInvokeSpecial;
    char want[65];
    int nwant = 0;
    if (has_recv) want[nwant++] = 'L';
    memcpy(want + nwant, impl_types, nimpl);
    nwant += nimpl;
    if (info->ncap + nsam != nwant) {
        throw_fmt("java/lang/IllegalArgumentException", "lambda arity: %s%s for %s.%s%s", m->name, m->desc,
                  java_name(impl->cls), impl->name, impl->desc);
        return;
    }
    Slot call_args[130];
    int pos = 0, k = 0;
    Object *created = 0;
    if (info->kind == REF_newInvokeSpecial) {
        if (!init_class(impl->cls)) return;
        created = alloc_object(impl->cls);
        if (!created) return;
        call_args[pos++].l = created;
    }
    Slot *sam_arg = args + 1;
    for (int i = 0; i < nwant; i++, k++) {
        char from;
        Slot v;
        if (i < info->ncap) {
            from = info->cap_types[i];
            v = FIELDS(self)[i];
        } else {
            from = sam_types[i - info->ncap];
            v = *sam_arg;
            sam_arg += wide(from) ? 2 : 1;
        }
        Slot out;
        if (!adapt(from, want[i], v, &out)) return;
        call_args[pos] = out;
        pos += wide(want[i]) ? 2 : 1;
    }
    Method *target = impl;
    if (info->kind == REF_invokeVirtual || info->kind == REF_invokeInterface) {
        Object *recv = call_args[0].l;
        if (!recv) {
            throw_new("java/lang/NullPointerException", 0);
            return;
        }
        if (!(impl->access & ACC_PRIVATE)) target = find_virtual(recv->cls, impl->name, impl->desc);
        if (!target) {
            throw_fmt("java/lang/AbstractMethodError", "%s.%s%s", java_name(recv->cls), impl->name, impl->desc);
            return;
        }
    } else if (info->kind == REF_invokeStatic) {
        if (!init_class(impl->cls)) return;
    }
    Slot r = call(target, call_args);
    if (vm.exc) return;
    char from = created ? 'L' : (impl->ret == '[' ? 'L' : impl->ret);
    if (created) r.l = created;
    char to = m->ret == '[' ? 'L' : m->ret;
    if (to == 'V') return;
    if (from == 'V') {
        ret->raw = 0;
        return;
    }
    adapt(from, to, r, ret);
}
