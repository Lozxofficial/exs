// Helpers for the built-in functions.
#ifndef EXS_PHP_LIB_H
#define EXS_PHP_LIB_H
#include "php.h"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"

#define NATIVE(name) static Value name(VM *vm, int argc, Value *argv)
#define ARG(i) ((i) < argc ? deref(argv[i]) : v_null())
#define HAS(i) ((i) < argc && deref(argv[i]).t != T_NULL && deref(argv[i]).t != T_UNDEF)

typedef struct NativeDef {
    const char *name;
    NativeFn fn;
    uint32_t byref; // arguments taken by reference
    bool rest;      // and every argument after the last one marked
} NativeDef;

void register_table(VM *vm, const NativeDef *defs);

static inline Str *arg_str(VM *vm, int argc, Value *argv, int i) {
    if (i >= argc) return str_new("", 0);
    return vm_to_str(vm, argv[i]);
}
static inline int64_t arg_int(int argc, Value *argv, int i, int64_t def) { return i < argc ? to_int(argv[i]) : def; }
static inline double arg_float(int argc, Value *argv, int i, double def) { return i < argc ? to_float(argv[i]) : def; }
static inline bool arg_bool(int argc, Value *argv, int i, bool def) { return i < argc ? to_bool(argv[i]) : def; }

// the array behind a by-reference argument, separated for writing
static inline Value *ref_target(Value *argv, int i) {
    Value *v = &argv[i];
    return v->t == T_REF ? &v->r->v : v;
}

static inline Value str_v(Str *s) { return v_str(s); }

// key_normalize, but *out is a new reference (key_normalize's is borrowed)
static inline bool key_own(Value k, Value *out) {
    if (!key_normalize(k, out)) return false;
    incref(*out);
    return true;
}

bool arg_array(VM *vm, const char *fn, int argc, Value *argv, int i, Arr **out);
bool vm_iterate(VM *vm, Value subject, bool (*fn)(VM *, Value k, Value v, void *), void *ctx);
Value php_sprintf(VM *vm, const char *fname, int argc, Value *argv);
void report_uncaught(VM *vm);

#endif
