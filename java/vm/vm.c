// VM start-up: memory, symbols and the classes the VM itself needs.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "jvm.h"

_Noreturn void fatal(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fflush(stdout);
    fprintf(stderr, "java: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    exit(70);
}

void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) fatal("out of native memory");
    return p;
}

void *xcalloc(size_t n, size_t size) {
    void *p = calloc(n ? n : 1, size ? size : 1);
    if (!p) fatal("out of native memory");
    return p;
}

void *xrealloc(void *p, size_t n) {
    p = realloc(p, n ? n : 1);
    if (!p) fatal("out of native memory");
    return p;
}

// --- symbols ---

typedef struct Sym {
    struct Sym *next;
    size_t len;
    char s[];
} Sym;

static Sym **syms;
static size_t sym_cap, sym_count;

static uint32_t sym_hash(const char *s, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ (uint8_t)s[i]) * 16777619u;
    return h;
}

const char *symn(const char *s, size_t n) {
    if (sym_count >= sym_cap) {
        size_t cap = sym_cap ? sym_cap * 2 : 4096;
        Sym **t = xcalloc(cap, sizeof(Sym *));
        for (size_t i = 0; i < sym_cap; i++)
            for (Sym *e = syms[i], *next; e; e = next) {
                next = e->next;
                uint32_t h = sym_hash(e->s, e->len) & (cap - 1);
                e->next = t[h];
                t[h] = e;
            }
        free(syms);
        syms = t;
        sym_cap = cap;
    }
    uint32_t h = sym_hash(s, n) & (sym_cap - 1);
    for (Sym *e = syms[h]; e; e = e->next)
        if (e->len == n && !memcmp(e->s, s, n)) return e->s;
    Sym *e = xmalloc(sizeof(Sym) + n + 1);
    e->len = n;
    memcpy(e->s, s, n);
    e->s[n] = 0;
    e->next = syms[h];
    syms[h] = e;
    sym_count++;
    return e->s;
}

const char *sym(const char *s) {
    return symn(s, strlen(s));
}

// --- start-up ---

static Class *core(const char *name) {
    Class *c = load_class(name);
    if (!c) fatal("the class library has no %s (is rt.jar installed?)", name);
    return c;
}

static int field_slot(Class *c, const char *name, const char *desc) {
    Field *f = find_field(c, sym(name), sym(desc));
    if (!f) fatal("%s has no field %s", c->name, name);
    return f->slot;
}

void vm_init(size_t heap_initial, size_t heap_max, int max_depth, size_t stack_slots) {
    vm.max_depth = max_depth;
    vm.frames = xcalloc(max_depth, sizeof(Frame));
    vm.stack = xcalloc(stack_slots, sizeof(Slot));
    vm.stack_end = vm.stack + stack_slots;
    vm.top = vm.stack;
    heap_init(heap_initial, heap_max);
    vm.c_object = core("java/lang/Object");
    vm.c_cloneable = core("java/lang/Cloneable");
    vm.c_serializable = core("java/io/Serializable");
    vm.c_string = core("java/lang/String");
    vm.c_class = core("java/lang/Class");
    vm.c_throwable = core("java/lang/Throwable");
    vm.c_ste = core("java/lang/StackTraceElement");
    vm.c_enum = core("java/lang/Enum");
    vm.c_record = core("java/lang/Record");
    vm.f_string_value = field_slot(vm.c_string, "value", "[C");
    vm.f_class_vmref = field_slot(vm.c_class, "vmref", "J");
    vm.f_enum_name = field_slot(vm.c_enum, "name", "Ljava/lang/String;");
    vm.f_enum_ordinal = field_slot(vm.c_enum, "ordinal", "I");
    static const char *boxes[] = {"java/lang/Boolean", "java/lang/Byte",  "java/lang/Character", "java/lang/Short",
                                  "java/lang/Integer", "java/lang/Long",  "java/lang/Float",     "java/lang/Double"};
    static const char *box_desc[] = {"Z", "B", "C", "S", "I", "J", "F", "D"};
    for (int i = 0; i < 8; i++) vm.f_box_value[i] = field_slot(core(boxes[i]), "value", box_desc[i]);
    Class *sys = core("java/lang/System");
    if (!init_class(sys)) {
        Object *e = vm.exc;
        vm.exc = 0;
        fprintf(stderr, "java: the class library failed to start (%s)\n", java_name(e->cls));
        exit(70);
    }
    heap_prepare_oom();
}
