// exs PHP: a PHP 8 compiler and virtual machine.
//
// A script is lexed (lexer.c), parsed into a syntax tree (parser.c), compiled
// to bytecode for a stack machine (compiler.c) and run by the VM (vm.c).
// Values are reference counted; arrays and strings are copied on write.
#ifndef EXS_PHP_H
#define EXS_PHP_H

#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <setjmp.h>
#include <ctype.h>

#define PHP_VERSION_STR "8.3.0"

// --- values -------------------------------------------------------------------------------------

enum {
    T_UNDEF, // an unset variable or array hole
    T_NULL,
    T_BOOL,
    T_INT,
    T_FLOAT,
    T_STR,
    T_ARR,
    T_OBJ,
    T_RES, // a resource: an open file
    T_REF, // a PHP reference (&): a shared box holding the value
    T_PTR, // internal: a C pointer (functions in tables, iterators)
    T_ITER,
};

typedef struct Str Str;
typedef struct Arr Arr;
typedef struct Obj Obj;
typedef struct Ref Ref;
typedef struct Res Res;
typedef struct Iter Iter;

typedef struct Value {
    uint8_t t;
    union {
        bool b;
        int64_t i;
        double d;
        Str *s;
        Arr *a;
        Obj *o;
        Ref *r;
        Res *res;
        Iter *it;
        void *p;
    };
} Value;

struct Str {
    int32_t rc;
    uint32_t hash; // 0: not computed
    size_t len;
    char data[];
};

struct Ref {
    int32_t rc;
    Value v;
};

struct Res {
    int32_t rc;
    int id;
    FILE *f;
    bool closed, is_dir;
    void *dir;
};

// An ordered hash table with int and string keys: PHP's array.
typedef struct Bucket {
    Value v;     // T_UNDEF: deleted
    Str *key;    // NULL: integer key
    int64_t ik;  // the integer key
    uint32_t h;
    int32_t next; // next bucket in the hash chain, -1 at the end
} Bucket;

struct Arr {
    int32_t rc;
    uint32_t used;  // buckets used (including deleted ones)
    uint32_t count; // live elements
    uint32_t cap;
    Bucket *b;
    int32_t *hash; // cap*2 slots, -1 empty
    int64_t next_index;
    uint32_t pos; // the internal pointer (current/next/reset)
};

typedef struct Class Class;
typedef struct Func Func;

struct Obj {
    int32_t rc;
    uint32_t id;
    Class *cls;
    Arr *props;
    // closures
    Func *fn;
    Value bound_this;
    Class *scope;
    Value *uses; // fn->nuses values
    // generators and other native objects
    void *native;
    bool destructed;
};

// --- functions and classes ----------------------------------------------------------------------

typedef struct VM VM;
typedef Value (*NativeFn)(VM *vm, int argc, Value *argv);

typedef struct Param {
    Str *name;
    bool byref, variadic, has_default;
    int promote; // constructor promotion: 0 no, else visibility flags
    bool to_float; // declared float: ints passed in become floats
} Param;

typedef struct Handler { // a try block
    int32_t start, end;  // [start, end) covered
    int32_t target;      // where to go with the exception in vm->pending
    int32_t sp;          // operand stack depth (above the locals) at the try
} Handler;

enum { // function flags
    F_STATIC = 1,
    F_BYREF_RET = 2,
    F_VARIADIC = 4,
    F_GENERATOR = 8,
    F_CLOSURE = 16,
    F_ABSTRACT = 32,
    F_PRIVATE = 64,
    F_PROTECTED = 128,
    F_ARROW = 256,
    F_RET_FLOAT = 512, // declared to return float
};

struct Func {
    Str *name;      // as written
    Class *scope;   // the class of a method
    int flags;
    int nparams, nrequired;
    Param *params;
    int nlocals;
    Str **local_names;
    int nuses; // closures: bound variables, in the slots after the params
    bool *use_byref;
    int32_t *code;
    int32_t *lines; // source line of each code word
    int ncode;
    Value *consts;
    int nconsts;
    Handler *handlers;
    int nhandlers;
    Ref **statics; // static variables
    int nstatics;
    void **cache; // per-call-site caches, indexed by a code operand
    int ncache;
    NativeFn native;
    uint32_t byref_mask; // natives: arguments taken by reference (bit i)
    bool byref_rest;     // natives: and all after the last bit
    const char *file;
    int line;
    int max_stack;
};

typedef struct PropDecl {
    Str *name;
    int flags; // F_STATIC, visibility
    int has_default;
} PropDecl;

enum { C_ABSTRACT = 1, C_INTERFACE = 2, C_TRAIT = 4, C_FINAL = 8, C_ENUM = 16 };

struct Class {
    Str *name;
    Str *lname;
    Str *parent_name;
    Class *parent;
    Str **iface_names;
    int niface_names;
    Class **ifaces; // all interfaces, inherited ones included
    int nifaces;
    Str **trait_names;
    int ntraits;
    int flags;
    Arr *consts;   // name -> value
    Arr *methods;  // lowercase name -> T_PTR Func
    Arr *defaults; // instance property defaults
    Arr *sprops;   // static properties: name -> T_REF
    Func *init;    // evaluates constants, defaults and static properties
    PropDecl *props;
    int nprops;
    bool linked, inited, initing;
    Func *ctor, *tostring, *get, *set, *call, *callstatic, *invoke, *destruct, *isset_m, *unset_m;
    // natives
    void (*free_native)(Obj *o);
    bool is_throwable;
    // enums
    bool backed;
    Arr *cases; // name -> object
};

// --- the syntax tree ----------------------------------------------------------------------------

typedef struct Node Node;
typedef struct NodeVec {
    Node **v;
    int n, cap;
} NodeVec;

typedef struct FuncDecl FuncDecl;
typedef struct ClassDecl ClassDecl;

struct Node {
    int kind;
    int line;
    int op;
    int flags;
    Node *a, *b, *c, *d;
    NodeVec k;     // children (args, statements, items)
    NodeVec k2, k3;
    Str *s;
    Value val;
    FuncDecl *fn;
    ClassDecl *cls;
};

struct FuncDecl {
    Str *name;
    int flags;
    Param *params;
    Node **defaults;
    int nparams;
    Node *body; // a block; arrow functions: the expression
    Str **uses;
    bool *use_byref;
    int nuses;
    int line;
    Func *compiled;
};

typedef struct MemberDecl {
    int kind; // 0 const, 1 prop, 2 method, 3 enum case
    int flags;
    Str *name;
    Node *expr;
    FuncDecl *fn;
} MemberDecl;

struct ClassDecl {
    Str *name;
    Str *parent;
    Str **ifaces;
    int nifaces;
    Str **traits;
    int ntraits;
    int flags;
    MemberDecl *m;
    int nm, capm;
    int line;
    bool backed;
};

enum {
    // expressions
    N_LIT = 1, N_INTERP, N_VAR, N_VARVAR, N_ARRAY, N_ITEM, N_DIM, N_PROP, N_SPROP, N_CCONST, N_CONST, N_NAME,
    N_CALL, N_MCALL, N_SCALL, N_NEW, N_BIN, N_AND, N_OR, N_XOR, N_COALESCE, N_UNARY, N_TERNARY, N_ASSIGN,
    N_ASSIGN_OP, N_ASSIGN_REF, N_INCDEC, N_CAST, N_ISSET, N_EMPTY, N_INSTANCEOF, N_CLOSURE, N_MATCH, N_ARM,
    N_LIST, N_PRINT, N_EXIT, N_CLONE, N_THROW, N_SILENCE, N_INCLUDE, N_YIELD, N_YIELD_FROM, N_SPREAD, N_NAMED,
    N_MAGIC, N_FCC, N_ANONCLASS,
    // statements
    N_ECHO, N_HTML, N_EXPR, N_IF, N_WHILE, N_DOWHILE, N_FOR, N_FOREACH, N_SWITCH, N_CASE, N_BREAK, N_CONTINUE,
    N_RETURN, N_BLOCK, N_FUNCDECL, N_CLASSDECL, N_TRY, N_CATCH, N_GLOBAL, N_STATIC, N_UNSET, N_CONSTDECL, N_NOP,
};

// --- the VM -------------------------------------------------------------------------------------

typedef struct Frame {
    Func *fn;
    Value *locals;
    Value this_v; // T_OBJ in methods
    Class *called; // static::
    struct Frame *prev;
    int pc;
    int argc;       // arguments passed (func_get_args)
    Value *extra;   // arguments beyond the parameters
    int nextra;
    Obj *closure;
    struct Gen *gen; // running a generator
    Value ret;
} Frame;

typedef struct Gen {
    Func *fn;
    Value this_v;
    Class *called;
    Obj *closure;
    Value *saved; // locals and operand stack while suspended
    int nsaved;
    int pc;
    Value *extra;
    int nextra, argc;
    bool started, finished, running;
    Value key, val, sent, retval;
    int64_t auto_key;
    Value delegate; // yield from: an array or generator
    uint32_t dpos;
} Gen;

struct Iter {
    int kind; // 0 array, 1 array by reference, 2 Iterator object, 3 generator
    Value subject;
    Ref *ref;
    uint32_t pos;
    bool started;
};

typedef struct OutBuf {
    char *s;
    size_t len, cap;
} OutBuf;

struct VM {
    Value *stack;
    Value *sp, *stack_end;
    Frame *frame;
    int depth;
    Value exception; // being thrown (T_OBJ) or T_UNDEF
    Arr *functions;  // lowercase name -> T_PTR Func
    Arr *classes;    // lowercase name -> T_PTR Class
    Arr *constants;  // name -> value
    Arr *globals_extra;
    Frame *main_frame;
    Func *main;
    const char *script;
    OutBuf *ob;
    int nob, capob;
    bool exiting;
    int exit_code;
    uint32_t next_obj_id;
    uint32_t *free_ids; // object ids to reuse, last freed first (as PHP does)
    int nfree_ids, capfree_ids;
    Arr *shutdown;
    Arr *included;
    uint64_t rng[2];
    bool rng_seeded;
    Value lvtmp;
    int warn_line;
    int silence;
    Value *reg; // the lvalue being built
    int lvk; // reg NULL: 1 string offset, 2 ArrayAccess, 3 __set
    Value lv_base, lv_key;
    Class *closure_class, *generator_class, *stdclass, *arrayaccess, *iterator_class, *aggregate_class, *countable, *throwable, *jsonser, *stringable, *unitenum, *backedenum;
    Str *script_path;
};

extern VM *g_vm;

// --- value helpers ------------------------------------------------------------------------------

static inline Value v_null(void) { Value v; v.t = T_NULL; v.i = 0; return v; }
static inline Value v_undef(void) { Value v; v.t = T_UNDEF; v.i = 0; return v; }
static inline Value v_bool(bool b) { Value v; v.t = T_BOOL; v.i = 0; v.b = b; return v; }
static inline Value v_int(int64_t i) { Value v; v.t = T_INT; v.i = i; return v; }
static inline Value v_float(double d) { Value v; v.t = T_FLOAT; v.d = d; return v; }
static inline Value v_str(Str *s) { Value v; v.t = T_STR; v.s = s; return v; }
static inline Value v_arr(Arr *a) { Value v; v.t = T_ARR; v.a = a; return v; }
static inline Value v_obj(Obj *o) { Value v; v.t = T_OBJ; v.o = o; return v; }
static inline Value v_ptr(void *p) { Value v; v.t = T_PTR; v.p = p; return v; }

void *xmalloc(size_t n);
void *xcalloc(size_t n, size_t m);
void *xrealloc(void *p, size_t n);

void val_free(Value v);
static inline void incref(Value v) {
    switch (v.t) {
    case T_STR: v.s->rc++; break;
    case T_ARR: v.a->rc++; break;
    case T_OBJ: v.o->rc++; break;
    case T_REF: v.r->rc++; break;
    case T_RES: v.res->rc++; break;
    default: break;
    }
}
static inline void decref(Value v) {
    switch (v.t) {
    case T_STR: if (--v.s->rc == 0) free(v.s); break;
    case T_ARR:
    case T_OBJ:
    case T_REF:
    case T_RES:
    case T_ITER: val_free(v); break;
    default: break;
    }
}
static inline Value deref(Value v) { return v.t == T_REF ? v.r->v : v; }
static inline Value copy_val(Value v) { // a new owned copy of a (dereferenced) value
    v = deref(v);
    incref(v);
    if (v.t == T_UNDEF) v.t = T_NULL;
    return v;
}

// strings
Str *str_new(const char *s, size_t n);
Str *str_alloc(size_t n);
Str *str_c(const char *s);
Str *str_fmt(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
Str *str_intern(const char *s); // a never-freed constant string
Str *str_lower(Str *s);
uint32_t str_hash(Str *s);
bool str_eq(Str *a, Str *b);
bool str_eqc(Str *a, const char *c);
static inline Value v_strc(const char *s) { return v_str(str_c(s)); }

// a growing byte buffer
typedef struct Buf {
    char *s;
    size_t len, cap;
} Buf;
void buf_put(Buf *b, const void *p, size_t n);
void buf_putc(Buf *b, char c);
void buf_puts(Buf *b, const char *s);
void buf_printf(Buf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
Str *buf_str(Buf *b); // takes the contents, resets b

// arrays
Arr *arr_new(uint32_t cap);
Arr *arr_dup(Arr *a);
Arr *arr_sep(Value *slot); // separate the array in slot for writing (copy if shared)
Value *arr_get(Arr *a, Value key);
Value *arr_get_str(Arr *a, Str *k);
Value *arr_get_cs(Arr *a, const char *k);
Value *arr_get_int(Arr *a, int64_t k);
Value *arr_lookup_or_add(Arr *a, Value key, bool *added); // for writing; key already normalized
void arr_set(Arr *a, Value key, Value v);              // takes v; key borrowed
void arr_set_str(Arr *a, Str *k, Value v);
void arr_set_cs(Arr *a, const char *k, Value v);
void arr_set_int(Arr *a, int64_t k, Value v);
void arr_push(Arr *a, Value v); // takes v
bool arr_del(Arr *a, Value key);
void arr_compact(Arr *a);
Value arr_key_at(Arr *a, uint32_t i);
bool key_normalize(Value k, Value *out); // to int or string key; false for illegal
uint32_t arr_next_live(Arr *a, uint32_t i);
void arr_reindex(Arr *a); // renumber integer keys from 0
#define ARR_FOREACH(a, i, bk) \
    for (uint32_t i = 0; i < (a)->used; i++) \
        for (Bucket *bk = &(a)->b[i]; bk && bk->v.t != T_UNDEF; bk = NULL)

// conversions and comparison
bool to_bool(Value v);
int64_t to_int(Value v);
double to_float(Value v);
Str *to_str(Value v); // new reference
Value to_number(Value v, bool *ok); // int or float
int numeric_str(const char *s, size_t n, int64_t *ip, double *dp, bool allow_trailing); // 0 no, 1 int, 2 float
bool loose_eq(Value a, Value b);
bool strict_eq(Value a, Value b);
int compare(Value a, Value b); // -1, 0, 1 (2: uncomparable, treated as 1)
void fmt_double(Buf *b, double d, int prec); // prec -1: shortest round trip
const char *type_name(Value v);
const char *type_name_dbg(Value v); // as var_dump/gettype

// objects and classes
Obj *obj_new(VM *vm, Class *c);
Class *class_find(VM *vm, Str *name, bool autoload);
Class *class_findc(VM *vm, const char *name);
bool class_is(Class *c, Class *of);
Func *class_method(Class *c, Str *lname);
Func *class_methodc(Class *c, const char *lname);
bool class_init(VM *vm, Class *c);
Value *obj_prop(Obj *o, Str *name);
Ref *class_sprop(VM *vm, Class *c, Str *name);
bool instance_of(Value v, Class *c);

// errors
void php_warning(VM *vm, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void php_notice(VM *vm, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void php_deprecated(VM *vm, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void throw_error(VM *vm, const char *cls, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
__attribute__((noreturn)) void php_fatal(VM *vm, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
int cur_line(VM *vm);

// output
void out_write(VM *vm, const char *s, size_t n);
void out_str(VM *vm, Str *s);
void out_cs(VM *vm, const char *s);
void out_flush(VM *vm);
void out_printf(VM *vm, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

// the compiler
Node *parse_program(const char *src, size_t len, const char *file, char **err);
Func *compile_program(VM *vm, Node *prog, const char *file, char **err);
void declare_classes(VM *vm, Node *prog);

// the VM
VM *vm_new(void);
int vm_run_main(VM *vm, Func *main);
bool vm_call(VM *vm, Value callable, int argc, Value *argv, Value *ret); // false: exception
bool vm_call_func(VM *vm, Func *f, Value this_v, Class *called, int argc, Value *argv, Value *ret, Obj *closure);
bool vm_call_method(VM *vm, Value obj, const char *lname, int argc, Value *argv, Value *ret);
bool callable_ok(VM *vm, Value c);
Str *callable_name(Value c);
Func *func_find(VM *vm, Str *name);
bool val_to_str_obj(VM *vm, Value v, Str **out); // with __toString; false on exception
Str *vm_to_str(VM *vm, Value v); // to_str with __toString
void vm_throw(VM *vm, Value exc);
Value make_exception(VM *vm, const char *cls, Str *msg);
void register_natives(VM *vm);
Func *native_func(const char *name, NativeFn fn);
void define_const(VM *vm, const char *name, Value v);
Value php_include(VM *vm, Str *path, bool once, bool require);

// printing values (output.c)
void var_dump(VM *vm, Buf *b, Value v, int indent);
void print_r(VM *vm, Buf *b, Value v, int indent);
void var_export(VM *vm, Buf *b, Value v, int indent);
bool json_encode(VM *vm, Buf *b, Value v, int flags, int depth);
Value json_decode(VM *vm, const char *s, size_t n, bool assoc, bool *ok);

// regex (regex.c)
typedef struct Regex Regex;
Regex *re_compile(const char *pat, size_t n, char *err, size_t errn);
int re_match(Regex *re, const char *s, size_t n, size_t start, int *caps); // caps: 2 per group; 1 match, 0 none
int re_ngroups(Regex *re);
const char *re_group_name(Regex *re, int i);
void re_free(Regex *re);
Regex *re_cached(VM *vm, Str *pattern);

#endif
