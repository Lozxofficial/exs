// exs JavaScript: the shared definitions of the engine.
//
// Source text goes through the lexer (lex.c) and parser (parse.c) into a
// syntax tree, which the compiler (compile.c) turns into bytecode for a
// stack machine (vm.c). Values live on a garbage-collected heap (gc.c);
// the built-in objects are in lib_*.c. Everything is compiled as one unit
// from src/js.c, so most functions are static.
#pragma once
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <strings.h>
#include <unistd.h>
extern char **environ;

#define JS_VERSION "1.0"

// --- values ---

typedef struct GCHdr {
    struct GCHdr *next;
    uint8_t type, mark;
} GCHdr;

enum { GC_STR, GC_SYM, GC_OBJ, GC_FUNC, GC_ENV };

typedef enum { T_UNDEF, T_NULL, T_BOOL, T_NUM, T_STR, T_SYM, T_OBJ, T_EMPTY, T_EXC } Tag;

struct Str;
struct Sym;
struct Obj;

typedef struct Value {
    uint32_t tag;
    union {
        double n;
        int b;
        struct Str *s;
        struct Sym *y;
        struct Obj *o;
        GCHdr *h;
    };
} Value;

// Strings are immutable UTF-16, like JavaScript's. Property names are
// interned, so two names are equal when their pointers are.
typedef struct Str {
    GCHdr h;
    uint32_t len, hash;
    uint8_t interned, index_state; // index_state: 0 unknown, 1 array index, 2 not
    uint32_t index;
    uint16_t c[];
} Str;

typedef struct Sym {
    GCHdr h;
    struct Str *desc;
} Sym;

typedef GCHdr *Key; // an interned Str or a Sym

enum { PF_ENUM = 1, PF_WRITE = 2, PF_CONF = 4, PF_ACCESSOR = 8 };
#define PF_DEFAULT (PF_ENUM | PF_WRITE | PF_CONF)
#define PF_HIDDEN (PF_WRITE | PF_CONF) // built-in methods: not enumerable

typedef struct Prop {
    Key key;
    uint8_t flags;
    Value v;   // the value, or the getter of an accessor
    Value set; // the setter of an accessor
} Prop;

enum {
    CLS_OBJECT, CLS_ARRAY, CLS_FUNCTION, CLS_NATIVE, CLS_BOUND, CLS_ERROR, CLS_BOOLEAN, CLS_NUMBER, CLS_STRING,
    CLS_SYMBOL, CLS_DATE, CLS_REGEXP, CLS_MAP, CLS_SET, CLS_WEAKMAP, CLS_WEAKSET, CLS_PROMISE, CLS_GENERATOR,
    CLS_ARGUMENTS, CLS_ITER, CLS_FORIN, CLS_ASYNCFN, CLS_PROXYLESS_END
};

struct Func;
struct Env;
typedef Value (*NativeFn)(Value thisv, int argc, Value *argv, struct Obj *self);

// Map and Set: insertion-ordered hash tables. Deleted entries leave a hole
// (key T_EMPTY) so iterators stay valid while the map changes.
typedef struct MapEnt {
    Value k, v;
    int32_t next; // hash chain
} MapEnt;
typedef struct MapData {
    MapEnt *ents;
    uint32_t n, cap, live;
    int32_t *buckets;
    uint32_t nbuckets;
} MapData;

// A suspended function: generators and async functions keep their stack
// segment here while they are not running.
typedef struct Gen {
    struct Func *func;
    struct Obj *callee;
    struct Env *env;
    Value thisv, newtarget;
    Value *saved; // args, slots and operands
    uint32_t nsaved, nargs, pc;
    struct Handler *handlers;
    uint32_t nhandlers;
    uint8_t state; // GEN_*
    uint8_t async; // async function (driven by promises) or async generator
    struct Obj *promise; // async function: its result
    // async generator: queued requests
    Value *queue; // [kind, value, promise] triples
    uint32_t qlen, qcap;
} Gen;
enum { GEN_START, GEN_SUSPENDED, GEN_RUNNING, GEN_DONE };

typedef struct Promise {
    uint8_t state; // 0 pending, 1 fulfilled, 2 rejected
    uint8_t handled;
    Value result;
    Value *reactions; // [onFulfilled, onRejected, child promise / capability] triples
    uint32_t nreact, capreact;
} Promise;

typedef struct Obj {
    GCHdr h;
    uint8_t cls, extensible, frozen;
    struct Obj *proto;
    Prop *props;
    uint32_t nprops, capprops;
    int32_t *idx; // hash index of props, once there are many
    uint32_t idxcap;
    // the elements of arrays (dense; holes are T_EMPTY)
    Value *items;
    uint32_t len, cap;
    union {
        struct {
            struct Func *func;
            struct Env *env;
            struct Obj *home;  // for super: the object the method was defined on
            Value thisv;       // arrow functions: the this of where they were made
            Value fields;      // class constructors: the field initializer
            Value newtarget;   // arrow functions
        } fn;
        struct {
            NativeFn fn;
            int magic;
            Value data[2];
        } nat;
        struct {
            Value target, thisv;
            Value *args;
            int argc;
        } bound;
        Value prim; // Boolean, Number, String, Symbol wrappers; Date's time
        struct {
            struct Regex *re;
            struct Str *source;
            int flags;
        } re;
        MapData *map;
        Promise *promise;
        Gen *gen;
        struct {
            Value obj;
            uint32_t i;
            uint8_t kind; // ITER_*
        } it;
        struct {
            Value *keys;
            uint32_t n, i;
            Value obj;
        } forin;
    } u;
} Obj;

enum { ITER_ARRAY_VALUES, ITER_ARRAY_KEYS, ITER_ARRAY_ENTRIES, ITER_STRING, ITER_MAP_KEYS, ITER_MAP_VALUES,
       ITER_MAP_ENTRIES, ITER_SET_VALUES, ITER_SET_ENTRIES, ITER_REGEXP_ALL };

// A closure's variables that inner functions use live in Envs.
typedef struct Env {
    GCHdr h;
    struct Env *parent;
    uint32_t n;
    Value v[];
} Env;

// Compiled code of one function.
enum {
    FN_ARROW = 1, FN_GENERATOR = 2, FN_ASYNC = 4, FN_METHOD = 8, FN_CTOR = 16, FN_DERIVED = 32,
    FN_CLASS = 64, FN_USES_ARGS = 128, FN_USES_THIS = 256, FN_FIELDS = 512, FN_GETTER = 1024, FN_STRICT = 2048
};
typedef struct Func {
    GCHdr h;
    uint8_t *code;
    uint32_t ncode;
    Value *consts;
    uint32_t nconsts;
    struct Func **funcs;
    uint32_t nfuncs;
    uint16_t nparams, length, nslots, flags;
    struct Str *name;
    struct Str *file;
    uint32_t *lines; // pairs: pc, line
    uint32_t nlines;
    uint32_t *calls; // triples: pc after a call, source range of its callee
    uint32_t ncalls;
    uint32_t start, end; // source range, for toString
    struct Str *source;
} Func;

typedef struct Handler {
    uint32_t frame;  // frame index
    uint32_t catch_pc;
    uint32_t sp;     // stack depth to restore, relative to the frame's base
    struct Env *env;
    uint8_t kind; // 0 catch, 1 finally
} Handler;

typedef struct Frame {
    Obj *callee; // NULL for the top-level script
    Func *func;
    uint8_t *pc;
    Value *args;  // the arguments as passed
    Value *base;  // the slots; operands follow
    uint32_t argc;
    Env *env;
    Value thisv, newtarget;
    Obj *gen;     // the generator object running in this frame
    uint8_t entry; // returning from this frame leaves run()
    uint8_t ctor;  // called by new: a non-object result means this
} Frame;

#define MAX_FRAMES 12000
#define STACK_SIZE (512 * 1024)

typedef struct Job {
    Value fn, arg, a2, a3;
    int kind;
} Job;

typedef struct Timer {
    double when;
    uint32_t id;
    uint32_t seq;
    double interval; // < 0: setTimeout
    Value fn;
    Value *args;
    int argc;
    bool cancelled;
} Timer;

typedef struct Rt {
    GCHdr *heap;
    size_t bytes, threshold;
    void **set; // every live heap object, for scanning the C stack
    size_t setn, setcap;
    void *cstack_base;

    Value *stack, *stack_end, *hwm;
    Frame frames[MAX_FRAMES];
    uint32_t nframes;
    Handler *handlers;
    uint32_t nhandlers, caphandlers;
    Value exc;
    bool has_exc;
    Value *sp;          // the top of the VM stack outside the running instruction
    Value retval;       // generator return(): the value being returned
    Value newtarget;    // native constructors: new.target (their this is T_EMPTY)
    Value suspended_value;
    int suspend;        // set by yield/await: SUSP_*
    int native_depth;

    Str **intern;
    uint32_t nintern, capintern;

    Obj *global;
    Obj *ObjectProto, *FunctionProto, *ArrayProto, *StringProto, *NumberProto, *BooleanProto, *SymbolProto,
        *ErrorProto, *IteratorProto, *ArrayIterProto, *StringIterProto, *MapIterProto, *SetIterProto,
        *RegExpIterProto, *GeneratorProto, *AsyncGeneratorProto, *AsyncFromSyncProto, *PromiseProto, *RegExpProto,
        *DateProto, *MapProto, *SetProto, *WeakMapProto, *WeakSetProto, *BigIntProto;
    Obj *errprotos[8];
    Obj *errctors[8];
    Obj *Promise, *Array, *Object, *Function;
    Obj *array_values, *retsig, *ticks;
    Obj *forin_dummy;

    Sym *sym_iterator, *sym_asyncIterator, *sym_hasInstance, *sym_toStringTag, *sym_toPrimitive,
        *sym_species, *sym_isConcatSpreadable;
    Obj *symregistry;

    Job *jobs;
    uint32_t jobhead, jobtail, jobcap;
    Timer *timers;
    uint32_t ntimers, captimers, timerseq, timerid;
    Obj **rejections; // rejected promises nobody handled (yet)
    uint32_t nrej, caprej;

    int argc;
    char **argv;
    const char *script;
    int exit_code;
    bool repl;
    bool dump;
    bool gc_stress; // JS_GC_STRESS: collect very often (for testing)
    double start_ms;
    int labelcounter;
} Rt;

extern Rt R;

#define V_UNDEF ((Value){.tag = T_UNDEF})
#define V_NULL ((Value){.tag = T_NULL})
#define V_EMPTY ((Value){.tag = T_EMPTY})
#define V_EXC ((Value){.tag = T_EXC})
#define V_TRUE ((Value){.tag = T_BOOL, .b = 1})
#define V_FALSE ((Value){.tag = T_BOOL, .b = 0})
static inline Value V_BOOL(int b) { return (Value){.tag = T_BOOL, .b = !!b}; }
static inline Value V_NUM(double n) { return (Value){.tag = T_NUM, .n = n}; }
static inline Value V_STR(Str *s) { return (Value){.tag = T_STR, .s = s}; }
static inline Value V_OBJ(Obj *o) { return (Value){.tag = T_OBJ, .o = o}; }
static inline Value V_SYM(Sym *y) { return (Value){.tag = T_SYM, .y = y}; }
#define IS_UNDEF(v) ((v).tag == T_UNDEF)
#define IS_NULLISH(v) ((v).tag <= T_NULL)
#define IS_NUM(v) ((v).tag == T_NUM)
#define IS_STR(v) ((v).tag == T_STR)
#define IS_OBJ(v) ((v).tag == T_OBJ)
#define IS_EXC(v) ((v).tag == T_EXC)
#define IS_EMPTY(v) ((v).tag == T_EMPTY)

#define TRY(v) do { if (IS_EXC(v)) return V_EXC; } while (0)

enum { E_ERROR, E_TYPE, E_RANGE, E_SYNTAX, E_REFERENCE, E_EVAL, E_URI, E_AGGREGATE };

// --- gc.c ---
static void *gc_alloc(size_t size, int type);
static void gc_maybe(void);
static void gc_collect(void);
static void *xmalloc(size_t n);
static void *xrealloc(void *p, size_t n);
static void *xcalloc(size_t n, size_t m);

// --- str.c ---
static Str *str_new(uint32_t len);
static Str *str_from_utf8(const char *s, size_t n);
static Str *str_c(const char *s);
static Str *intern_str(Str *s);
static Str *intern_c(const char *s);
static Str *intern_utf8(const char *s, size_t n);
static Str *str_concat(Str *a, Str *b);
static Str *str_sub(Str *s, uint32_t from, uint32_t to);
static bool str_eq(Str *a, Str *b);
static int str_cmp(Str *a, Str *b);
static char *str_utf8(Str *s, size_t *outlen); // malloc'd
static uint32_t str_hash(Str *s);
static bool str_is_index(Str *s, uint32_t *out);
static Str *str_from_index(uint32_t i);
static Str *num_to_str(double d);
static double str_to_num(Str *s);
static void num_format(double d, char *buf); // shortest round-trip, JS style
static double parse_number_exact(const char *s, size_t n);

// string builder
typedef struct SB {
    uint16_t *c;
    uint32_t len, cap;
} SB;
static void sb_init(SB *b);
static void sb_ch(SB *b, uint32_t ch);
static void sb_str(SB *b, Str *s);
static void sb_cstr(SB *b, const char *s);
static void sb_u16(SB *b, const uint16_t *c, uint32_t n);
static Str *sb_done(SB *b);
static void sb_free(SB *b);

// --- obj.c ---
static Obj *obj_new(Obj *proto, int cls);
static Obj *obj_plain(void);
static Obj *array_new(uint32_t n);
static Prop *obj_find(Obj *o, Key k);
static Prop *obj_lookup(Obj *o, Key k, Obj **owner);
static bool obj_define(Obj *o, Key k, Value v, int flags);
static void obj_define_accessor(Obj *o, Key k, Value get, Value set, int flags);
static bool obj_delete(Obj *o, Key k);
static Value get(Value obj, Key k);
static Value get_v(Value obj, Value key);
static Value set(Value obj, Key k, Value v); // returns v or EXC
static Value set_v(Value obj, Value key, Value v);
static Value get_index(Value obj, uint32_t i);
static Value set_index(Value obj, uint32_t i, Value v);
static Value has_v(Value obj, Value key);
static bool has_key(Obj *o, Key k);
static Value delete_v(Value obj, Value key);
static Key to_key(Value v); // NULL on exception
static Key key_c(const char *s);
static void array_push(Obj *a, Value v);
static void array_set_len(Obj *a, uint32_t n);
static Value get_length(Value o, uint32_t *len);
static void own_keys(Obj *o, Value **out, uint32_t *n, bool include_symbols, bool include_strings, bool only_enum);
static bool is_array_index_key(Key k, uint32_t *i);
static Str *key_str(Key k);

// --- conv ---
static bool truthy(Value v);
static Value to_number(Value v);     // V_NUM or EXC
static double to_num_d(Value v, bool *err);
static Value to_string(Value v);     // V_STR or EXC
static Value to_primitive(Value v, int hint); // 0 default, 1 number, 2 string
static Value to_object(Value v);
static Value to_property_key(Value v);
static double to_integer(double d);
static int32_t to_int32(double d);
static uint32_t to_uint32(double d);
static bool strict_equals(Value a, Value b);
static Value loose_equals(Value a, Value b);
static bool same_value_zero(Value a, Value b);
static bool same_value(Value a, Value b);
static Str *type_of(Value v);
static bool is_callable(Value v);
static bool is_constructor(Value v);
static Str *to_display(Value v); // String(v) without throwing

// --- errors ---
static Value throw_error(int type, const char *fmt, ...);
static Value throw_value(Value v);
static Obj *make_error(int type, Str *msg);

// --- vm.c ---
static Value call(Value fn, Value thisv, int argc, Value *argv);
static Value construct(Value fn, int argc, Value *argv, Value newtarget);
static Value call_method(Value obj, Key name, int argc, Value *argv);
static Value run_script(Func *f);
static Value get_iterator(Value obj, bool async);
static Value iter_step(Value iter, Value next, bool *done); // EXC, or the value
static void iter_close(Value iter);
static void enqueue_job(Value fn, Value arg, Value a2, Value a3, int kind);
static void run_jobs(void);
static void run_event_loop(void);

// --- natives ---
static Obj *native_new(const char *name, NativeFn fn, int length, int magic);
static Obj *defn(Obj *o, const char *name, NativeFn fn, int length);
static Obj *defn_m(Obj *o, const char *name, NativeFn fn, int length, int magic);
static void defv(Obj *o, const char *name, Value v);
static Obj *make_function(Func *f, Env *env, Obj *home);
static Value make_iter_result(Value v, bool done);

// promises
static Obj *promise_new(void);
static void promise_resolve(Obj *p, Value v);
static void promise_reject(Obj *p, Value v);
static void promise_then(Obj *p, Value onf, Value onr, Obj *child);
static Value promise_resolved(Value v); // Promise.resolve(v)

// printing
static Str *inspect(Value v, int depth, bool colors);
static void print_uncaught(Value e);

// regex.c
typedef struct Regex Regex;
static Regex *regex_compile(const uint16_t *src, uint32_t n, int flags, char *err, size_t errsz);
static int regex_exec(Regex *re, const uint16_t *s, uint32_t n, uint32_t start, int *caps);
static int regex_ncaps(Regex *re);
static Str *regex_group_name(Regex *re, int i);
static void regex_free(Regex *re);
enum { RE_G = 1, RE_I = 2, RE_M = 4, RE_S = 8, RE_Y = 16, RE_U = 32, RE_D = 64 };

static Str *S(const char *s); // interned, cached common names
