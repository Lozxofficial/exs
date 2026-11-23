// The bytecode interpreter, constant pool resolution, exceptions and boxing.
//
// Java calls do not recurse in C: a call pushes a Frame and the loop goes on
// in the callee, so deep Java recursion only needs the Java stack. C code
// calling Java (natives, class initialization, lambdas) runs a nested loop
// with call().
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "jvm.h"

VM vm;

// --- constant pool ---

static const char *utf8_at(Class *c, int i) {
    return c->cp[i].v.utf8;
}

Class *cp_class(Class *c, int i) {
    CPEntry *e = &c->cp[i];
    if (e->resolved) return e->v.cls;
    Class *k = load_class(utf8_at(c, e->a));
    if (!k) return 0;
    e->v.cls = k;
    e->resolved = 1;
    return k;
}

static void name_and_type(Class *c, int nat, const char **name, const char **desc) {
    *name = utf8_at(c, c->cp[nat].a);
    *desc = utf8_at(c, c->cp[nat].b);
}

Field *cp_field(Class *c, int i, bool is_static) {
    CPEntry *e = &c->cp[i];
    if (e->resolved) return e->v.field;
    Class *k = cp_class(c, e->a);
    if (!k) return 0;
    const char *name, *desc;
    name_and_type(c, e->b, &name, &desc);
    Field *f = find_field(k, name, desc);
    if (!f) {
        throw_fmt("java/lang/NoSuchFieldError", "%s", name);
        return 0;
    }
    if (!!(f->access & ACC_STATIC) != is_static) {
        throw_fmt("java/lang/IncompatibleClassChangeError", "field %s.%s", java_name(k), name);
        return 0;
    }
    e->v.field = f;
    e->resolved = 1;
    return f;
}

Method *cp_method(Class *c, int i) {
    CPEntry *e = &c->cp[i];
    if (e->resolved) return e->v.method;
    Class *k = cp_class(c, e->a);
    if (!k) return 0;
    const char *name, *desc;
    name_and_type(c, e->b, &name, &desc);
    Method *m = resolve_method(k, name, desc);
    if (!m) {
        throw_fmt("java/lang/NoSuchMethodError", "'%s %s.%s'", desc, java_name(k), name);
        return 0;
    }
    e->v.method = m;
    e->resolved = 1;
    return m;
}

Object *cp_string(Class *c, int i) {
    CPEntry *e = &c->cp[i];
    if (e->resolved) return e->v.str;
    const char *s = utf8_at(c, e->a);
    Object *str = new_string_mutf8(s, strlen(s));
    if (!str) return 0;
    e->v.str = intern(str);
    e->resolved = 1;
    return e->v.str;
}

// --- exceptions ---

Object *new_instance(const char *cname, const char *desc, Slot *args) {
    Class *c = load_class(cname);
    if (!c || !init_class(c)) return 0;
    Method *ctor = find_method(c, sym("<init>"), sym(desc));
    if (!ctor) fatal("%s has no constructor %s", cname, desc);
    Object *o = alloc_object(c);
    if (!o) return 0;
    Slot a[8];
    a[0].l = o;
    int n = ctor->arg_slots - 1;
    if (n > 7) fatal("too many constructor arguments");
    for (int i = 0; i < n; i++) a[i + 1] = args[i];
    call(ctor, a);
    return vm.exc ? 0 : o;
}

void throw_new(const char *cls, const char *msg) {
    Object *saved = vm.exc;
    vm.exc = 0;
    Slot a[1];
    a[0].l = msg ? new_string(msg) : 0;
    if (msg && !a[0].l) return;
    Object *e = new_instance(cls, "(Ljava/lang/String;)V", a);
    if (e) vm.exc = e;
    else if (!vm.exc) vm.exc = saved;
}

void throw_fmt(const char *cls, const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    throw_new(cls, buf);
}

int line_of(Method *m, int pc) {
    int line = -1, best_pc = -1;
    for (int i = 0; i < m->nlines; i++)
        if (m->lines[i].pc <= pc && m->lines[i].pc > best_pc) {
            best_pc = m->lines[i].pc;
            line = m->lines[i].line;
        }
    return line;
}

// StackTraceElement[] for the frames below the throwable's constructors.
Object *stack_trace(Object *throwable) {
    int top = vm.depth - 1;
    while (top >= 0) {
        Method *m = vm.frames[top].m;
        if (m->name == sym("fillInStackTrace") ||
            (m->name == sym("<init>") && is_subclass(m->cls, vm.c_throwable)))
            top--;
        else
            break;
    }
    int n = top + 1;
    Method **ms = xmalloc((n ? n : 1) * sizeof(Method *));
    int *pcs = xmalloc((n ? n : 1) * sizeof(int));
    for (int i = 0; i < n; i++) {
        Frame *f = &vm.frames[top - i];
        ms[i] = f->m;
        pcs[i] = f->m->code ? (int)(f->pc - f->m->code) - 1 : -1;
    }
    Object *arr = new_object_array(vm.c_ste, n);
    for (int i = 0; arr && i < n; i++) {
        Slot a[4];
        a[0].l = new_string(java_name(ms[i]->cls));
        a[1].l = new_string(ms[i]->name);
        a[2].l = ms[i]->cls->source_file ? new_string(ms[i]->cls->source_file) : 0;
        a[3].i = pcs[i] >= 0 ? line_of(ms[i], pcs[i]) : -1;
        Object *e = new_instance("java/lang/StackTraceElement", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;I)V", a);
        if (!e) break;
        ADATA(arr, Object *)[i] = e;
    }
    free(ms);
    free(pcs);
    return arr;
}

void print_exception(Object *e) {
    vm.exc = 0;
    Class *t = load_class("java/lang/Thread");
    Method *m = t ? find_method(t, sym("dispatchUncaughtException"), sym("(Ljava/lang/Throwable;)V")) : 0;
    if (m && init_class(t)) {
        Slot a[1] = {{.l = e}};
        call(m, a);
    }
    if (vm.exc) {
        vm.exc = 0;
        fprintf(stderr, "Exception in thread \"main\" %s\n", java_name(e->cls));
    }
}

// --- boxing ---

static const char box_types[] = "ZBCSIJFD";
static const char *box_names[] = {"java/lang/Boolean", "java/lang/Byte",    "java/lang/Character", "java/lang/Short",
                                  "java/lang/Integer", "java/lang/Long",    "java/lang/Float",     "java/lang/Double"};

static int box_index(char t) {
    const char *p = strchr(box_types, t);
    return p && t ? (int)(p - box_types) : -1;
}

char box_type(Class *c) {
    for (int i = 0; i < 8; i++)
        if (c->name == sym(box_names[i])) return box_types[i];
    return 0;
}

Object *box(char type, Slot v) {
    int i = box_index(type);
    if (i < 0) return v.l;
    Class *c = load_class(box_names[i]);
    if (!c || !init_class(c)) return 0;
    char desc[32];
    snprintf(desc, sizeof desc, "(%c)L%s;", type, box_names[i]);
    Method *m = find_method(c, sym("valueOf"), sym(desc));
    if (!m) fatal("%s.valueOf is missing", box_names[i]);
    Slot a[2];
    a[0] = v;
    return call(m, a).l;
}

// Unboxes o into the primitive type t, widening as method handles do
// (an Integer gives a long or a double too).
Slot unbox(Object *o, char t) {
    Slot r = {.raw = 0};
    if (!o) {
        throw_new("java/lang/NullPointerException", 0);
        return r;
    }
    char from = box_type(o->cls);
    int fi = box_index(from);
    if (fi < 0) {
        throw_fmt("java/lang/ClassCastException", "class %s cannot be cast to a primitive %c", java_name(o->cls), t);
        return r;
    }
    Slot v = FIELDS(o)[vm.f_box_value[fi]];
    if (from == t) return v;
    int64_t iv = 0;
    double dv = 0;
    bool is_float = false;
    switch (from) {
    case 'Z': iv = v.i; break;
    case 'B':
    case 'C':
    case 'S':
    case 'I': iv = v.i; break;
    case 'J': iv = v.j; break;
    case 'F':
        dv = v.f;
        is_float = true;
        break;
    case 'D':
        dv = v.d;
        is_float = true;
        break;
    }
    switch (t) {
    case 'J':
        if (is_float) break;
        r.j = iv;
        return r;
    case 'F': r.f = is_float ? (float)dv : (float)iv; return r;
    case 'D': r.d = is_float ? dv : (double)iv; return r;
    case 'I':
        if (is_float || from == 'J' || from == 'Z') break;
        r.i = (int32_t)iv;
        return r;
    case 'S':
        if (from != 'B') break;
        r.i = (int32_t)iv;
        return r;
    }
    throw_fmt("java/lang/ClassCastException", "class %s cannot be converted to %c", java_name(o->cls), t);
    return r;
}

Object *to_jstring(char type, Slot v) {
    char buf[64];
    switch (type) {
    case 'Z': return new_string(v.i ? "true" : "false");
    case 'C': {
        uint16_t c = (uint16_t)v.i;
        return new_string_utf16(&c, 1);
    }
    case 'B':
    case 'S':
    case 'I': snprintf(buf, sizeof buf, "%d", v.i); return new_string(buf);
    case 'J': snprintf(buf, sizeof buf, "%lld", (long long)v.j); return new_string(buf);
    case 'F': format_float(v.f, buf); return new_string(buf);
    case 'D': format_double(v.d, buf); return new_string(buf);
    }
    if (!v.l) return new_string("null");
    if (v.l->cls == vm.c_string) return v.l;
    Slot a[1] = {{.l = v.l}};
    Object *s = call_virtual("toString", "()Ljava/lang/String;", a).l;
    if (vm.exc) return 0;
    return s ? s : new_string("null");
}

// --- calls ---

static Slot ret_value; // what the frame a nested loop started with returned
static void run(int base);

#define STACK_MARGIN 4096 // slots kept for the constructor of StackOverflowError
#define FRAME_MARGIN 64

static bool overflowing; // making a StackOverflowError, in the margin

// Pushes a frame for m with its locals at `locals`; false (with
// StackOverflowError pending) when there is no room.
static bool push_frame(Method *m, Slot *locals) {
    Slot *end = locals + m->max_locals + m->max_stack;
    if (vm.depth >= vm.max_depth || end > vm.stack_end) fatal("Java stack exhausted");
    if (!overflowing && (vm.depth >= vm.max_depth - FRAME_MARGIN || end > vm.stack_end - STACK_MARGIN)) {
        overflowing = true;
        throw_new("java/lang/StackOverflowError", 0);
        overflowing = false;
        return false;
    }
    Frame *f = &vm.frames[vm.depth++];
    f->m = m;
    f->locals = locals;
    f->sp = locals + m->max_locals;
    f->pc = m->code;
    vm.top = end;
    return true;
}

Slot call(Method *m, Slot *args) {
    Slot r = {.raw = 0};
    if (m->lambda) {
        lambda_invoke(m, args, &r);
        return r;
    }
    if (m->access & ACC_NATIVE) {
        if (!m->native) {
            throw_fmt("java/lang/UnsatisfiedLinkError", "%s.%s%s", java_name(m->cls), m->name, m->desc);
            return r;
        }
        m->native(args, &r);
        return r;
    }
    if (!m->code) {
        throw_fmt("java/lang/AbstractMethodError", "%s.%s%s", java_name(m->cls), m->name, m->desc);
        return r;
    }
    Slot *saved_top = vm.top;
    Slot *locals = vm.top;
    if (locals + m->arg_slots > vm.stack_end) fatal("Java stack exhausted");
    memcpy(locals, args, m->arg_slots * sizeof(Slot));
    int base = vm.depth;
    if (push_frame(m, locals)) run(base);
    vm.top = saved_top;
    r = ret_value;
    return r;
}

Slot call_virtual(const char *name, const char *desc, Slot *args) {
    Slot r = {.raw = 0};
    Object *recv = args[0].l;
    if (!recv) {
        throw_new("java/lang/NullPointerException", 0);
        return r;
    }
    Method *m = find_virtual(recv->cls, sym(name), sym(desc));
    if (!m) {
        throw_fmt("java/lang/AbstractMethodError", "%s.%s%s", java_name(recv->cls), name, desc);
        return r;
    }
    return call(m, args);
}

// --- the interpreter loop ---

static inline int16_t s2(const uint8_t *p) {
    return (int16_t)(p[0] << 8 | p[1]);
}
static inline uint16_t u2(const uint8_t *p) {
    return (uint16_t)(p[0] << 8 | p[1]);
}
static inline int32_t s4(const uint8_t *p) {
    return (int32_t)((uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]);
}

static int32_t d2i(double d) {
    if (d != d) return 0;
    if (d >= 2147483647.0) return INT32_MAX;
    if (d <= -2147483648.0) return INT32_MIN;
    return (int32_t)d;
}
static int64_t d2l(double d) {
    if (d != d) return 0;
    if (d >= 9223372036854775807.0) return INT64_MAX;
    if (d <= -9223372036854775808.0) return INT64_MIN;
    return (int64_t)d;
}

static Object *multi_array(Class *c, int32_t *counts, int dims) {
    if (dims < 1) { // JVMS 6.5 multianewarray: dimensions must be 1 or more
        throw_fmt("java/lang/ClassFormatError", "multianewarray with %d dimensions", dims);
        return 0;
    }
    for (int i = 0; i < dims; i++)
        if (counts[i] < 0) {
            throw_fmt("java/lang/NegativeArraySizeException", "%d", counts[i]);
            return 0;
        }
    Object *a = alloc_array(c, counts[0]);
    if (!a || dims == 1) return a;
    for (int32_t i = 0; i < counts[0]; i++) {
        Object *sub = multi_array(c->elem_cls, counts + 1, dims - 1);
        if (!sub) return 0;
        ADATA(a, Object *)[i] = sub;
    }
    return a;
}

static const char *array_desc(int atype) {
    static const char *t[] = {[4] = "Z", [5] = "C", [6] = "F", [7] = "D", [8] = "B", [9] = "S", [10] = "I", [11] = "J"};
    return atype >= 4 && atype <= 11 ? t[atype] : 0;
}

static void run(int base) {
    Frame *f = &vm.frames[vm.depth - 1];
    Method *m = f->m;
    Class *cls = m->cls;
    uint8_t *code = m->code, *pc = f->pc, *ip;
    Slot *locals = f->locals, *sp = f->sp;
    Method *target;
    Object *o;

#define SYNC() (f->pc = pc, f->sp = sp)
#define RELOAD()                                                                                                       \
    do {                                                                                                               \
        f = &vm.frames[vm.depth - 1];                                                                                  \
        m = f->m;                                                                                                      \
        cls = m->cls;                                                                                                  \
        code = m->code;                                                                                                \
        pc = f->pc;                                                                                                    \
        locals = f->locals;                                                                                            \
        sp = f->sp;                                                                                                    \
    } while (0)
#define THROW()                                                                                                        \
    do {                                                                                                               \
        pc = ip + 1;                                                                                                   \
        goto exception;                                                                                                \
    } while (0)
#define CHECK()                                                                                                        \
    do {                                                                                                               \
        if (vm.exc) THROW();                                                                                           \
    } while (0)
#define NPE()                                                                                                          \
    do {                                                                                                               \
        SYNC();                                                                                                        \
        char *msg_ = npe_message(m, (int)(ip - code));                                                                 \
        throw_new("java/lang/NullPointerException", msg_);                                                             \
        free(msg_);                                                                                                    \
        THROW();                                                                                                       \
    } while (0)
#define ARRAY_CHECK(a, i)                                                                                              \
    do {                                                                                                               \
        if (!(a)) NPE();                                                                                               \
        if ((uint32_t)(i) >= (uint32_t)ALEN(a)) {                                                                      \
            SYNC();                                                                                                    \
            throw_fmt("java/lang/ArrayIndexOutOfBoundsException", "Index %d out of bounds for length %d", (i),         \
                      ALEN(a));                                                                                        \
            THROW();                                                                                                   \
        }                                                                                                              \
    } while (0)
#define BRANCH(cond)                                                                                                   \
    do {                                                                                                               \
        if (cond) pc = ip + s2(ip + 1);                                                                                \
        else pc = ip + 3;                                                                                              \
    } while (0)

    for (;;) {
        ip = pc;
        uint8_t op = *pc++;
        switch (op) {
        case 0x00: break;
        case 0x01: (sp++)->l = 0; break;
        case 0x02:
        case 0x03:
        case 0x04:
        case 0x05:
        case 0x06:
        case 0x07:
        case 0x08: (sp++)->i = op - 0x03; break;
        case 0x09:
        case 0x0a:
            sp->j = op - 0x09;
            sp += 2;
            break;
        case 0x0b:
        case 0x0c:
        case 0x0d: (sp++)->f = (float)(op - 0x0b); break;
        case 0x0e:
        case 0x0f:
            sp->d = op - 0x0e;
            sp += 2;
            break;
        case 0x10: (sp++)->i = (int8_t)*pc++; break;
        case 0x11:
            (sp++)->i = s2(pc);
            pc += 2;
            break;
        case 0x12:
        case 0x13: {
            int i = op == 0x12 ? *pc++ : u2(pc);
            if (op == 0x13) pc += 2;
            CPEntry *e = &cls->cp[i];
            switch (e->tag) {
            case CONST_Integer: (sp++)->i = e->v.i; break;
            case CONST_Float: (sp++)->f = e->v.f; break;
            case CONST_String:
                SYNC();
                o = cp_string(cls, i);
                CHECK();
                (sp++)->l = o;
                break;
            case CONST_Class: {
                SYNC();
                Class *k = cp_class(cls, i);
                CHECK();
                (sp++)->l = class_mirror(k);
                break;
            }
            default:
                SYNC();
                throw_fmt("java/lang/UnsupportedOperationException", "ldc of constant type %d", e->tag);
                THROW();
            }
            break;
        }
        case 0x14: {
            CPEntry *e = &cls->cp[u2(pc)];
            pc += 2;
            sp->j = e->v.j;
            sp += 2;
            break;
        }
        // loads
        case 0x15:
        case 0x17:
        case 0x19: *sp++ = locals[*pc++]; break;
        case 0x16:
        case 0x18:
            *sp = locals[*pc++];
            sp += 2;
            break;
        case 0x1a:
        case 0x1b:
        case 0x1c:
        case 0x1d: *sp++ = locals[op - 0x1a]; break;
        case 0x1e:
        case 0x1f:
        case 0x20:
        case 0x21:
            *sp = locals[op - 0x1e];
            sp += 2;
            break;
        case 0x22:
        case 0x23:
        case 0x24:
        case 0x25: *sp++ = locals[op - 0x22]; break;
        case 0x26:
        case 0x27:
        case 0x28:
        case 0x29:
            *sp = locals[op - 0x26];
            sp += 2;
            break;
        case 0x2a:
        case 0x2b:
        case 0x2c:
        case 0x2d: *sp++ = locals[op - 0x2a]; break;
        // array loads
        case 0x2e:
        case 0x30: {
            int32_t i = sp[-1].i;
            o = sp[-2].l;
            ARRAY_CHECK(o, i);
            sp -= 2;
            (sp++)->i = ADATA(o, int32_t)[i];
            break;
        }
        case 0x2f:
        case 0x31: {
            int32_t i = sp[-1].i;
            o = sp[-2].l;
            ARRAY_CHECK(o, i);
            sp -= 2;
            sp->j = ADATA(o, int64_t)[i];
            sp += 2;
            break;
        }
        case 0x32: {
            int32_t i = sp[-1].i;
            o = sp[-2].l;
            ARRAY_CHECK(o, i);
            sp -= 2;
            (sp++)->l = ADATA(o, Object *)[i];
            break;
        }
        case 0x33: {
            int32_t i = sp[-1].i;
            o = sp[-2].l;
            ARRAY_CHECK(o, i);
            sp -= 2;
            (sp++)->i = ADATA(o, int8_t)[i];
            break;
        }
        case 0x34: {
            int32_t i = sp[-1].i;
            o = sp[-2].l;
            ARRAY_CHECK(o, i);
            sp -= 2;
            (sp++)->i = ADATA(o, uint16_t)[i];
            break;
        }
        case 0x35: {
            int32_t i = sp[-1].i;
            o = sp[-2].l;
            ARRAY_CHECK(o, i);
            sp -= 2;
            (sp++)->i = ADATA(o, int16_t)[i];
            break;
        }
        // stores
        case 0x36:
        case 0x38:
        case 0x3a: locals[*pc++] = *--sp; break;
        case 0x37:
        case 0x39:
            sp -= 2;
            locals[*pc++] = *sp;
            break;
        case 0x3b:
        case 0x3c:
        case 0x3d:
        case 0x3e: locals[op - 0x3b] = *--sp; break;
        case 0x3f:
        case 0x40:
        case 0x41:
        case 0x42:
            sp -= 2;
            locals[op - 0x3f] = *sp;
            break;
        case 0x43:
        case 0x44:
        case 0x45:
        case 0x46: locals[op - 0x43] = *--sp; break;
        case 0x47:
        case 0x48:
        case 0x49:
        case 0x4a:
            sp -= 2;
            locals[op - 0x47] = *sp;
            break;
        case 0x4b:
        case 0x4c:
        case 0x4d:
        case 0x4e: locals[op - 0x4b] = *--sp; break;
        // array stores
        case 0x4f:
        case 0x51: {
            int32_t i = sp[-2].i;
            o = sp[-3].l;
            ARRAY_CHECK(o, i);
            ADATA(o, int32_t)[i] = sp[-1].i;
            sp -= 3;
            break;
        }
        case 0x50:
        case 0x52: {
            int32_t i = sp[-3].i;
            o = sp[-4].l;
            ARRAY_CHECK(o, i);
            ADATA(o, int64_t)[i] = sp[-2].j;
            sp -= 4;
            break;
        }
        case 0x53: {
            Object *v = sp[-1].l;
            int32_t i = sp[-2].i;
            o = sp[-3].l;
            ARRAY_CHECK(o, i);
            if (v && !is_subclass(v->cls, o->cls->elem_cls)) {
                SYNC();
                throw_new("java/lang/ArrayStoreException", java_name(v->cls));
                THROW();
            }
            ADATA(o, Object *)[i] = v;
            sp -= 3;
            break;
        }
        case 0x54: {
            int32_t i = sp[-2].i;
            o = sp[-3].l;
            ARRAY_CHECK(o, i);
            ADATA(o, int8_t)[i] = (int8_t)(o->cls->elem_type == 'Z' ? sp[-1].i & 1 : sp[-1].i);
            sp -= 3;
            break;
        }
        case 0x55:
        case 0x56: {
            int32_t i = sp[-2].i;
            o = sp[-3].l;
            ARRAY_CHECK(o, i);
            ADATA(o, uint16_t)[i] = (uint16_t)sp[-1].i;
            sp -= 3;
            break;
        }
        // stack
        case 0x57: sp--; break;
        case 0x58: sp -= 2; break;
        case 0x59:
            *sp = sp[-1];
            sp++;
            break;
        case 0x5a: { // dup_x1
            Slot a = sp[-1], b = sp[-2];
            sp[-2] = a;
            sp[-1] = b;
            sp[0] = a;
            sp++;
            break;
        }
        case 0x5b: { // dup_x2
            Slot a = sp[-1], b = sp[-2], c = sp[-3];
            sp[-3] = a;
            sp[-2] = c;
            sp[-1] = b;
            sp[0] = a;
            sp++;
            break;
        }
        case 0x5c: // dup2
            sp[0] = sp[-2];
            sp[1] = sp[-1];
            sp += 2;
            break;
        case 0x5d: { // dup2_x1
            Slot a = sp[-1], b = sp[-2], c = sp[-3];
            sp[-3] = b;
            sp[-2] = a;
            sp[-1] = c;
            sp[0] = b;
            sp[1] = a;
            sp += 2;
            break;
        }
        case 0x5e: { // dup2_x2
            Slot a = sp[-1], b = sp[-2], c = sp[-3], d = sp[-4];
            sp[-4] = b;
            sp[-3] = a;
            sp[-2] = d;
            sp[-1] = c;
            sp[0] = b;
            sp[1] = a;
            sp += 2;
            break;
        }
        case 0x5f: {
            Slot a = sp[-1];
            sp[-1] = sp[-2];
            sp[-2] = a;
            break;
        }
        // arithmetic
        case 0x60: sp[-2].i = (int32_t)((uint32_t)sp[-2].i + (uint32_t)sp[-1].i), sp--; break;
        case 0x61: sp[-4].j = (int64_t)((uint64_t)sp[-4].j + (uint64_t)sp[-2].j), sp -= 2; break;
        case 0x62: sp[-2].f += sp[-1].f, sp--; break;
        case 0x63: sp[-4].d += sp[-2].d, sp -= 2; break;
        case 0x64: sp[-2].i = (int32_t)((uint32_t)sp[-2].i - (uint32_t)sp[-1].i), sp--; break;
        case 0x65: sp[-4].j = (int64_t)((uint64_t)sp[-4].j - (uint64_t)sp[-2].j), sp -= 2; break;
        case 0x66: sp[-2].f -= sp[-1].f, sp--; break;
        case 0x67: sp[-4].d -= sp[-2].d, sp -= 2; break;
        case 0x68: sp[-2].i = (int32_t)((uint32_t)sp[-2].i * (uint32_t)sp[-1].i), sp--; break;
        case 0x69: sp[-4].j = (int64_t)((uint64_t)sp[-4].j * (uint64_t)sp[-2].j), sp -= 2; break;
        case 0x6a: sp[-2].f *= sp[-1].f, sp--; break;
        case 0x6b: sp[-4].d *= sp[-2].d, sp -= 2; break;
        case 0x6c:
        case 0x70: {
            int32_t b = sp[-1].i, a = sp[-2].i;
            if (!b) {
                SYNC();
                throw_new("java/lang/ArithmeticException", "/ by zero");
                THROW();
            }
            if (b == -1) sp[-2].i = op == 0x6c ? (int32_t)(0u - (uint32_t)a) : 0;
            else sp[-2].i = op == 0x6c ? a / b : a % b;
            sp--;
            break;
        }
        case 0x6d:
        case 0x71: {
            int64_t b = sp[-2].j, a = sp[-4].j;
            if (!b) {
                SYNC();
                throw_new("java/lang/ArithmeticException", "/ by zero");
                THROW();
            }
            if (b == -1) sp[-4].j = op == 0x6d ? (int64_t)(0ull - (uint64_t)a) : 0;
            else sp[-4].j = op == 0x6d ? a / b : a % b;
            sp -= 2;
            break;
        }
        case 0x6e: sp[-2].f /= sp[-1].f, sp--; break;
        case 0x6f: sp[-4].d /= sp[-2].d, sp -= 2; break;
        case 0x72: sp[-2].f = fmodf(sp[-2].f, sp[-1].f), sp--; break;
        case 0x73: sp[-4].d = fmod(sp[-4].d, sp[-2].d), sp -= 2; break;
        case 0x74: sp[-1].i = (int32_t)(0u - (uint32_t)sp[-1].i); break;
        case 0x75: sp[-2].j = (int64_t)(0ull - (uint64_t)sp[-2].j); break;
        case 0x76: sp[-1].f = -sp[-1].f; break;
        case 0x77: sp[-2].d = -sp[-2].d; break;
        case 0x78: sp[-2].i = (int32_t)((uint32_t)sp[-2].i << (sp[-1].i & 31)), sp--; break;
        case 0x79: sp[-3].j = (int64_t)((uint64_t)sp[-3].j << (sp[-1].i & 63)), sp--; break;
        case 0x7a: sp[-2].i = sp[-2].i >> (sp[-1].i & 31), sp--; break;
        case 0x7b: sp[-3].j = sp[-3].j >> (sp[-1].i & 63), sp--; break;
        case 0x7c: sp[-2].i = (int32_t)((uint32_t)sp[-2].i >> (sp[-1].i & 31)), sp--; break;
        case 0x7d: sp[-3].j = (int64_t)((uint64_t)sp[-3].j >> (sp[-1].i & 63)), sp--; break;
        case 0x7e: sp[-2].i &= sp[-1].i, sp--; break;
        case 0x7f: sp[-4].j &= sp[-2].j, sp -= 2; break;
        case 0x80: sp[-2].i |= sp[-1].i, sp--; break;
        case 0x81: sp[-4].j |= sp[-2].j, sp -= 2; break;
        case 0x82: sp[-2].i ^= sp[-1].i, sp--; break;
        case 0x83: sp[-4].j ^= sp[-2].j, sp -= 2; break;
        case 0x84:
            locals[pc[0]].i = (int32_t)((uint32_t)locals[pc[0]].i + (uint32_t)(int8_t)pc[1]);
            pc += 2;
            break;
        // conversions
        case 0x85: {
            int64_t v = sp[-1].i;
            sp[-1].j = v;
            sp++;
            break;
        }
        case 0x86: sp[-1].f = (float)sp[-1].i; break;
        case 0x87: {
            double v = sp[-1].i;
            sp[-1].d = v;
            sp++;
            break;
        }
        case 0x88: {
            int32_t v = (int32_t)sp[-2].j;
            sp--;
            sp[-1].i = v;
            break;
        }
        case 0x89: {
            float v = (float)sp[-2].j;
            sp--;
            sp[-1].f = v;
            break;
        }
        case 0x8a: sp[-2].d = (double)sp[-2].j; break;
        case 0x8b: sp[-1].i = d2i(sp[-1].f); break;
        case 0x8c: {
            int64_t v = d2l(sp[-1].f);
            sp[-1].j = v;
            sp++;
            break;
        }
        case 0x8d: {
            double v = sp[-1].f;
            sp[-1].d = v;
            sp++;
            break;
        }
        case 0x8e: {
            int32_t v = d2i(sp[-2].d);
            sp--;
            sp[-1].i = v;
            break;
        }
        case 0x8f: sp[-2].j = d2l(sp[-2].d); break;
        case 0x90: {
            float v = (float)sp[-2].d;
            sp--;
            sp[-1].f = v;
            break;
        }
        case 0x91: sp[-1].i = (int8_t)sp[-1].i; break;
        case 0x92: sp[-1].i = (uint16_t)sp[-1].i; break;
        case 0x93: sp[-1].i = (int16_t)sp[-1].i; break;
        // comparisons
        case 0x94: {
            int64_t b = sp[-2].j, a = sp[-4].j;
            sp -= 3;
            sp[-1].i = a < b ? -1 : a > b;
            break;
        }
        case 0x95:
        case 0x96: {
            float b = sp[-1].f, a = sp[-2].f;
            sp--;
            sp[-1].i = a < b ? -1 : a > b ? 1 : a == b ? 0 : (op == 0x95 ? -1 : 1);
            break;
        }
        case 0x97:
        case 0x98: {
            double b = sp[-2].d, a = sp[-4].d;
            sp -= 3;
            sp[-1].i = a < b ? -1 : a > b ? 1 : a == b ? 0 : (op == 0x97 ? -1 : 1);
            break;
        }
        case 0x99: sp--; BRANCH(sp->i == 0); break;
        case 0x9a: sp--; BRANCH(sp->i != 0); break;
        case 0x9b: sp--; BRANCH(sp->i < 0); break;
        case 0x9c: sp--; BRANCH(sp->i >= 0); break;
        case 0x9d: sp--; BRANCH(sp->i > 0); break;
        case 0x9e: sp--; BRANCH(sp->i <= 0); break;
        case 0x9f: sp -= 2; BRANCH(sp[0].i == sp[1].i); break;
        case 0xa0: sp -= 2; BRANCH(sp[0].i != sp[1].i); break;
        case 0xa1: sp -= 2; BRANCH(sp[0].i < sp[1].i); break;
        case 0xa2: sp -= 2; BRANCH(sp[0].i >= sp[1].i); break;
        case 0xa3: sp -= 2; BRANCH(sp[0].i > sp[1].i); break;
        case 0xa4: sp -= 2; BRANCH(sp[0].i <= sp[1].i); break;
        case 0xa5: sp -= 2; BRANCH(sp[0].l == sp[1].l); break;
        case 0xa6: sp -= 2; BRANCH(sp[0].l != sp[1].l); break;
        case 0xa7: pc = ip + s2(ip + 1); break;
        case 0xa8: // jsr (old class files)
            (sp++)->raw = (uint64_t)(ip + 3 - code);
            pc = ip + s2(ip + 1);
            break;
        case 0xa9: pc = code + locals[*pc].raw; break;
        case 0xaa: {
            uint8_t *p = code + ((ip - code + 4) & ~3);
            int32_t def = s4(p), lo = s4(p + 4), hi = s4(p + 8), v = (--sp)->i;
            pc = ip + (v >= lo && v <= hi ? s4(p + 12 + 4 * (v - lo)) : def);
            break;
        }
        case 0xab: {
            uint8_t *p = code + ((ip - code + 4) & ~3);
            int32_t def = s4(p), n = s4(p + 4), v = (--sp)->i;
            int32_t off = def, lo = 0, hi = n - 1;
            while (lo <= hi) {
                int32_t mid = (lo + hi) / 2, key = s4(p + 8 + 8 * mid);
                if (key == v) {
                    off = s4(p + 12 + 8 * mid);
                    break;
                }
                if (key < v) lo = mid + 1;
                else hi = mid - 1;
            }
            pc = ip + off;
            break;
        }
        // returns
        case 0xac:
        case 0xad:
        case 0xae:
        case 0xaf:
        case 0xb0:
        case 0xb1: {
            int n = op == 0xb1 ? 0 : (op == 0xad || op == 0xaf) ? 2 : 1;
            Slot v = n ? sp[-n] : (Slot){.raw = 0};
            vm.depth--;
            if (vm.depth == base) {
                ret_value = v;
                return;
            }
            Slot *dst = locals;
            RELOAD();
            pc = f->pc;
            sp = dst;
            if (n) {
                *sp = v;
                sp += n;
            }
            vm.top = f->locals + m->max_locals + m->max_stack;
            break;
        }
        // fields
        case 0xb2:
        case 0xb3: {
            SYNC();
            Field *fl = cp_field(cls, u2(pc), true);
            CHECK();
            if (fl->cls->state != CLASS_INITIALIZED && !init_class(fl->cls)) THROW();
            Slot *s = &fl->cls->statics[fl->slot];
            bool wide = fl->desc[0] == 'J' || fl->desc[0] == 'D';
            if (op == 0xb2) {
                *sp = *s;
                sp += wide ? 2 : 1;
            } else {
                sp -= wide ? 2 : 1;
                *s = *sp;
            }
            pc += 2;
            break;
        }
        case 0xb4: {
            CPEntry *e = &cls->cp[u2(pc)];
            Field *fl = e->resolved ? e->v.field : (SYNC(), cp_field(cls, u2(pc), false));
            CHECK();
            bool wide = fl->desc[0] == 'J' || fl->desc[0] == 'D';
            o = sp[-1].l;
            if (!o) NPE();
            sp[-1] = FIELDS(o)[fl->slot];
            if (wide) sp++;
            pc += 2;
            break;
        }
        case 0xb5: {
            CPEntry *e = &cls->cp[u2(pc)];
            Field *fl = e->resolved ? e->v.field : (SYNC(), cp_field(cls, u2(pc), false));
            CHECK();
            bool wide = fl->desc[0] == 'J' || fl->desc[0] == 'D';
            sp -= wide ? 2 : 1;
            o = sp[-1].l;
            if (!o) NPE();
            FIELDS(o)[fl->slot] = *sp;
            sp--;
            pc += 2;
            break;
        }
        // calls
        case 0xb6:
        case 0xb9: {
            int idx = u2(pc);
            CPEntry *e = &cls->cp[idx];
            Method *rm = e->resolved ? e->v.method : (SYNC(), cp_method(cls, idx));
            CHECK();
            o = sp[-rm->arg_slots].l;
            if (!o) NPE();
            if (rm->access & ACC_PRIVATE) {
                target = rm;
            } else if (o->cls == e->cache_cls) {
                target = e->cache_method;
            } else {
                target = find_virtual(o->cls, rm->name, rm->desc);
                if (!target) {
                    SYNC();
                    throw_fmt("java/lang/AbstractMethodError", "Receiver class %s does not define or inherit %s%s",
                              java_name(o->cls), rm->name, rm->desc);
                    THROW();
                }
                e->cache_cls = o->cls;
                e->cache_method = target;
            }
            pc += op == 0xb9 ? 4 : 2;
            goto invoke;
        }
        case 0xb7: {
            int idx = u2(pc);
            CPEntry *e = &cls->cp[idx];
            Method *rm = e->resolved ? e->v.method : (SYNC(), cp_method(cls, idx));
            CHECK();
            target = rm;
            if (rm->name != sym("<init>") && !(rm->access & ACC_PRIVATE) && !(rm->cls->access & ACC_INTERFACE) &&
                (cls->access & ACC_SUPER) && cls->super && rm->cls != cls && is_subclass(cls, rm->cls)) {
                target = find_virtual(cls->super, rm->name, rm->desc);
                if (!target) target = rm;
            }
            if (!sp[-rm->arg_slots].l) NPE();
            pc += 2;
            goto invoke;
        }
        case 0xb8: {
            int idx = u2(pc);
            CPEntry *e = &cls->cp[idx];
            target = e->resolved ? e->v.method : (SYNC(), cp_method(cls, idx));
            CHECK();
            if (target->cls->state != CLASS_INITIALIZED) {
                SYNC();
                if (!init_class(target->cls)) THROW();
            }
            pc += 2;
            goto invoke;
        }
        case 0xba: {
            SYNC();
            CallSite *cs = indy_resolve(cls, u2(pc));
            CHECK();
            pc += 4;
            SYNC();
            if (!indy_invoke(cs, &sp)) THROW();
            break;
        }
        // objects
        case 0xbb: {
            SYNC();
            Class *k = cp_class(cls, u2(pc));
            CHECK();
            if (k->state != CLASS_INITIALIZED && !init_class(k)) THROW();
            if (k->access & (ACC_ABSTRACT | ACC_INTERFACE)) {
                throw_new("java/lang/InstantiationError", java_name(k));
                THROW();
            }
            o = alloc_object(k);
            CHECK();
            (sp++)->l = o;
            pc += 2;
            break;
        }
        case 0xbc: {
            SYNC();
            const char *t = array_desc(*pc);
            if (!t) fatal("bad newarray type %d", *pc);
            o = new_array(t[0], sp[-1].i);
            CHECK();
            sp[-1].l = o;
            pc++;
            break;
        }
        case 0xbd: {
            SYNC();
            Class *k = cp_class(cls, u2(pc));
            CHECK();
            o = new_object_array(k, sp[-1].i);
            CHECK();
            sp[-1].l = o;
            pc += 2;
            break;
        }
        case 0xbe:
            if (!sp[-1].l) NPE();
            sp[-1].i = ALEN(sp[-1].l);
            break;
        case 0xbf:
            o = (--sp)->l;
            if (!o) NPE();
            vm.exc = o;
            THROW();
        case 0xc0:
        case 0xc1: {
            CPEntry *e = &cls->cp[u2(pc)];
            Class *k = e->resolved ? e->v.cls : (SYNC(), cp_class(cls, u2(pc)));
            CHECK();
            o = sp[-1].l;
            if (op == 0xc0) {
                if (o && !is_subclass(o->cls, k)) {
                    SYNC();
                    throw_fmt("java/lang/ClassCastException", "class %s cannot be cast to class %s",
                              java_name(o->cls), java_name(k));
                    THROW();
                }
            } else {
                sp[-1].i = o && is_subclass(o->cls, k);
            }
            pc += 2;
            break;
        }
        case 0xc2:
        case 0xc3:
            if (!(--sp)->l) {
                sp++;
                NPE();
            }
            break;
        case 0xc4: {
            uint8_t wop = *pc++;
            int i = u2(pc);
            pc += 2;
            switch (wop) {
            case 0x15:
            case 0x17:
            case 0x19: *sp++ = locals[i]; break;
            case 0x16:
            case 0x18:
                *sp = locals[i];
                sp += 2;
                break;
            case 0x36:
            case 0x38:
            case 0x3a: locals[i] = *--sp; break;
            case 0x37:
            case 0x39:
                sp -= 2;
                locals[i] = *sp;
                break;
            case 0x84:
                locals[i].i = (int32_t)((uint32_t)locals[i].i + (uint32_t)(int32_t)s2(pc));
                pc += 2;
                break;
            case 0xa9: pc = code + locals[i].raw; break;
            default: fatal("bad wide opcode %#x", wop);
            }
            break;
        }
        case 0xc5: {
            SYNC();
            Class *k = cp_class(cls, u2(pc));
            CHECK();
            int dims = pc[2];
            int32_t counts[256];
            for (int i = 0; i < dims; i++) counts[i] = sp[i - dims].i;
            o = multi_array(k, counts, dims);
            CHECK();
            sp -= dims;
            (sp++)->l = o;
            pc += 3;
            break;
        }
        case 0xc6: sp--; BRANCH(!sp->l); break;
        case 0xc7: sp--; BRANCH(sp->l != 0); break;
        case 0xc8: pc = ip + s4(ip + 1); break;
        case 0xc9:
            (sp++)->raw = (uint64_t)(ip + 5 - code);
            pc = ip + s4(ip + 1);
            break;
        default: fatal("unknown opcode %#x in %s.%s", op, cls->name, m->name);
        }
        continue;

    invoke: {
        Slot *args = sp - target->arg_slots;
        if (target->code && !target->lambda && !(target->access & ACC_NATIVE)) {
            SYNC();
            f->sp = args;
            if (!push_frame(target, args)) THROW();
            RELOAD();
            continue;
        }
        SYNC();
        Slot r = call(target, args);
        sp = args;
        if (vm.exc) THROW();
        if (target->ret != 'V') {
            *sp = r;
            sp += (target->ret == 'J' || target->ret == 'D') ? 2 : 1;
        }
        continue;
    }

    exception: {
        // pc is just past the opcode of the instruction that threw
        for (;;) {
            Object *ex = vm.exc;
            int off = (int)(pc - 1 - code);
            int handler = -1;
            for (int i = 0; i < m->nhandlers && handler < 0; i++) {
                ExHandler *h = &m->handlers[i];
                if (off < h->start || off >= h->end) continue;
                if (h->type) {
                    vm.exc = 0;
                    f->pc = pc;
                    Class *k = cp_class(cls, h->type);
                    if (!k) {
                        ex = vm.exc; // the catch type does not load: that is thrown instead
                        continue;
                    }
                    vm.exc = ex;
                    if (!is_subclass(ex->cls, k)) continue;
                }
                handler = h->handler;
            }
            if (handler >= 0) {
                vm.exc = 0;
                sp = locals + m->max_locals;
                (sp++)->l = ex;
                pc = code + handler;
                break;
            }
            vm.exc = ex;
            vm.depth--;
            if (vm.depth == base) {
                ret_value.raw = 0;
                return;
            }
            RELOAD();
            vm.top = f->locals + m->max_locals + m->max_stack;
        }
        continue;
    }
    }
}
