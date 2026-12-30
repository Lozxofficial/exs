// exs Python: a Python 3 compiler and virtual machine written for exs.
//
// Source goes through the lexer (lex.c) and the parser (parse.c) into a
// syntax tree, the compiler (compile.c) turns the tree into bytecode, one
// code object per module, function, class body and comprehension, and the
// virtual machine (vm.c) runs the bytecode. Every value is an object (obj.c)
// with a type; garbage is found by marking from the running frames and
// swept (gc.c).
//
// Conventions: a function returning Obj * returns NULL when it raised an
// exception (vm.exc says which); one returning int returns -1.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>

#define PY_VERSION "3.12.0"
#define PY_VERSION_HEX_MINOR 12

typedef struct Obj Obj;
typedef struct Type Type;
typedef struct Frame Frame;
typedef struct Code Code;

// --- objects ---

struct Obj {
    Type *type;
    Obj *gcnext;
    uint32_t mark;          // the collection that last found it in use
    uint32_t size;          // bytes allocated (0: a static object)
};

enum Layout {
    L_OBJECT, L_NONE, L_NOTIMPL, L_ELLIPSIS, L_BOOL, L_INT, L_FLOAT, L_STR, L_BYTES,
    L_TUPLE, L_LIST, L_DICT, L_SETOBJ, L_FROZENSET, L_RANGE, L_SLICE,
    L_FUNC, L_BUILTIN, L_METHOD, L_TYPE, L_INSTANCE, L_MODULE, L_CODE, L_CELL,
    L_GEN, L_ITER, L_PROPERTY, L_STATICMETHOD, L_CLASSMETHOD, L_SUPER, L_FILE,
    L_DICTVIEW, L_FRAME, L_BIG, L_BYTEARRAY,
};

typedef struct Big {        // an arbitrary-size integer: sign and magnitude
    int sign;               // -1, 0 or 1
    int n, cap;             // limbs used, allocated
    uint32_t *d;            // least significant first
} Big;

typedef struct { Obj h; int64_t v; Big *big; } IntObj;   // big != NULL: the value is big
typedef struct { Obj h; double v; } FloatObj;
typedef struct { Obj h; int64_t len, clen, hash; char s[]; } StrObj;  // UTF-8; clen code points
typedef struct { Obj h; int64_t len, hash; unsigned char s[]; } BytesObj;
typedef struct { Obj h; int64_t len, cap; unsigned char *s; } ByteArrayObj;
typedef struct { Obj h; int64_t n; Obj *items[]; } TupleObj;
typedef struct { Obj h; int64_t n, cap; Obj **items; } ListObj;

typedef struct { Obj *k, *v; int64_t h; } Entry;
typedef struct {            // dict: entries in insertion order, an index of them by hash
    Obj h;
    int64_t n, live, cap;   // entries used (deleted ones too), live entries, entries allocated
    Entry *e;
    int32_t *ix;            // -1 empty, -2 deleted, else an entry
    int64_t isize;          // index slots, a power of 2
} DictObj;
typedef struct {            // set and frozenset: CPython's table, iterated in slot order
    Obj h;
    int64_t used, fill, mask;
    Entry *t;               // k NULL: empty; k == &dummy: deleted
    int64_t hash;
} SetObj;
typedef struct { Obj h; int64_t start, stop, step; } RangeObj;
typedef struct { Obj h; Obj *start, *stop, *step; } SliceObj;
typedef struct { Obj h; Obj *v; } CellObj;
typedef struct { Obj h; Obj *dict; Obj *name; } ModuleObj;
typedef struct { Obj h; Obj *dict; } InstanceObj;
typedef struct { Obj h; Obj *fget, *fset, *fdel, *doc; } PropertyObj;
typedef struct { Obj h; Obj *f; } WrapObj;      // staticmethod, classmethod
typedef struct { Obj h; Type *t; Obj *obj; } SuperObj;
typedef struct { Obj h; Obj *func, *self; } MethodObj;
typedef struct { Obj h; Obj *dict; int kind; } DictViewObj;   // 0 keys, 1 values, 2 items

typedef Obj *(*CFunc)(Obj *self, int argc, Obj **argv, Obj *kwnames);
typedef struct {
    Obj h;
    const char *name;
    CFunc fn;
    Obj *self;              // bound to (a module or an object), or NULL
    int method;             // called as a method: argv[0] is self
} BuiltinObj;

typedef struct {
    Obj h;
    Code *code;
    Obj *globals;           // dict
    Obj *defaults;          // tuple or NULL
    Obj *kwdefaults;        // dict or NULL
    Obj *closure;           // tuple of cells or NULL
    Obj *name, *qualname, *module, *doc;
    Obj *dict;              // attributes, made when first set
    Obj *annotations;
} FuncObj;

enum { GEN_GENERATOR, GEN_COROUTINE };
typedef struct {
    Obj h;
    Frame *frame;
    Obj *name;
    int running, done;
} GenObj;

// iterators written in C
enum IterKind {
    IT_SEQ, IT_LIST, IT_TUPLE, IT_STR, IT_BYTES, IT_RANGE, IT_DICT, IT_SET, IT_ENUMERATE,
    IT_ZIP, IT_MAP, IT_FILTER, IT_REVERSED, IT_CALLABLE, IT_FILE,
};
typedef struct {
    Obj h;
    int kind;
    Obj *src;               // what is iterated
    int64_t i, n, step;
    Obj *a, *b;             // function, sentinel, list of iterators...
} IterObj;

typedef struct {
    Obj h;
    FILE *f;
    Obj *name, *mode;
    int closed, binary, readable, writable, owned;
} FileObj;

// --- types ---

struct Type {
    Obj h;
    Obj *name;              // str
    Type *base;             // the first base, or NULL for object
    Obj *bases;             // tuple
    Obj *mro;               // tuple of types, this one first
    Obj *dict;              // dict
    int layout;             // what its instances are made of (enum Layout)
    int builtin;            // a type exs Python defines (attributes can't be set)
    int final;              // can't be subclassed
    int has_getattr, has_setattr;   // a class with __getattr__ / __setattr__ in its MRO
    Obj *module;
};

// --- code and frames ---

enum CodeFlags {
    CO_VARARGS = 1, CO_VARKW = 2, CO_GENERATOR = 4, CO_CLASS = 8, CO_MODULE = 16,
    CO_NESTED = 32, CO_COMPREHENSION = 64,
};

struct Code {
    Obj h;
    uint32_t *ops;          // opcode | arg << 8
    int nops;
    int *lines;             // a line per instruction
    Obj *consts;            // list
    Obj *names;             // tuple of str: globals, attributes, imports
    Obj *varnames;          // tuple of str: arguments first, then the other locals
    Obj *cellvars;          // tuple of str: locals that nested functions use
    Obj *freevars;          // tuple of str: variables of enclosing functions
    int *cell2arg;          // per cell variable: the argument it starts as, or -1
    int argcount, posonlycount, kwonlycount;
    int nlocals, ncells, nfrees, stacksize;
    int flags, firstline;
    Obj *name, *qualname, *filename;
};

enum BlockKind { B_TRY, B_WITH };
typedef struct { int handler, sp, excdepth; } Block;
#define MAX_BLOCKS 32

struct Frame {
    Obj h;
    Code *code;
    Obj *globals, *builtins;
    Obj *locals;            // a dict for module and class bodies, else NULL
    Obj **fast;             // nlocals locals, then the cells and free variables, then the stack
    Obj **cells;
    Obj **stack;
    int sp, ip, line;
    int nblocks;
    Block blocks[MAX_BLOCKS];
    Frame *back;
    GenObj *gen;
    int excbase;            // depth of the exception stack when the frame started
    int nvals;
    Obj *vals[];
};

// --- the virtual machine's state ---

typedef struct {
    Obj *exc;               // the exception being raised, or NULL
    Frame *frame;           // the running frame
    int depth, maxdepth;    // nested calls, recursion limit
    int native;             // C code that called back into Python (no collecting then)
    Obj **excstack;         // exceptions being handled (bare raise re-raises the top)
    int nexc, capexc;
    Obj *builtins;          // dict
    Obj *modules;           // dict: sys.modules
    Obj *path;              // list: sys.path
    Obj *argv;
    Obj *tb;                // list of (file, line, function) as an exception unwinds
    int tb_fresh;
    Obj *main_dir;
    const char *home;       // where exs Python is installed (lib/python below)
    int exit_code;
} VM;
extern VM vm;

// --- types every file uses ---

extern Type type_type, object_type, none_type, notimpl_type, ellipsis_type, bool_type, int_type,
    float_type, str_type, bytes_type, bytearray_type, tuple_type, list_type, dict_type, set_type,
    frozenset_type, range_type, slice_type, func_type, builtin_type, method_type, module_type,
    code_type, cell_type, gen_type, iter_type, property_type, staticmethod_type,
    classmethod_type, super_type, file_type, dictview_type, frame_type;

extern Obj none_obj, notimpl_obj, ellipsis_obj;
extern IntObj true_obj, false_obj;
#define None (&none_obj)
#define True ((Obj *)&true_obj)
#define False ((Obj *)&false_obj)
#define NotImpl (&notimpl_obj)
#define Ellipsis (&ellipsis_obj)

// exception types
extern Type *BaseException, *Exception, *StopIteration, *ArithmeticError, *ZeroDivisionError,
    *OverflowError, *AssertionError, *AttributeError, *LookupError, *IndexError, *KeyError,
    *NameError, *UnboundLocalError, *TypeError, *ValueError, *RuntimeError, *RecursionError,
    *NotImplementedError, *ImportError, *ModuleNotFoundError, *OSError, *FileNotFoundError,
    *SyntaxError, *IndentationError, *KeyboardInterrupt, *SystemExit, *EOFError,
    *UnicodeError, *UnicodeDecodeError, *MemoryError, *GeneratorExit, *StopAsyncIteration,
    *FileExistsError, *IsADirectoryError, *NotADirectoryError, *PermissionError,
    *UnicodeEncodeError, *FloatingPointError, *BufferError, *EnvironmentError, *IOError,
    *ConnectionError, *TimeoutError, *BrokenPipeError, *ProcessLookupError, *ChildProcessError,
    *InterruptedError, *BlockingIOError, *ReferenceError, *SystemError, *TabError,
    *Warning, *UserWarning, *DeprecationWarning, *RuntimeWarning, *SyntaxWarning,
    *FutureWarning, *PendingDeprecationWarning, *ImportWarning, *UnicodeWarning,
    *BytesWarning, *ResourceWarning, *EncodingWarning, *StopAsyncIteration;

#define TYPE(o) (((Obj *)(o))->type)
#define LAYOUT(o) (TYPE(o)->layout)
#define IS(o, t) (LAYOUT(o) == t##_type.layout)   // also instances of subclasses
#define IS_EXACT(o, t) (TYPE(o) == &t##_type)
// an instance of a user class derived from a built-in type (class D(dict)):
// the built-in object with a pointer to its attribute dict at its end
static inline int is_subinst(Obj *o) {
    Type *t = o->type;
    return !t->builtin && t->layout != L_INSTANCE && t->layout != L_TYPE;
}
static inline Obj **slot_dict(Obj *o) { return (Obj **)((char *)o + o->size - sizeof(Obj *)); }
static inline int is_int(Obj *o) { return o->type->layout == L_INT || o->type->layout == L_BOOL; }
static inline int is_str(Obj *o) { return o->type->layout == L_STR; }
static inline int is_type(Obj *o) { return o->type->layout == L_TYPE; }
#define I(o) ((IntObj *)(o))
#define S(o) ((StrObj *)(o))
#define T(o) ((TupleObj *)(o))
#define L(o) ((ListObj *)(o))
#define D(o) ((DictObj *)(o))
#define SET(o) ((SetObj *)(o))
#define TY(o) ((Type *)(o))
#define F(o) ((FuncObj *)(o))

// --- gc.c: allocation and collection ---
void *gc_alloc(Type *t, size_t size);
void gc_collect(void);
void gc_init(void *stack_base);
extern int gc_paused;           // while > 0 nothing is collected (the compiler runs so)
void mark_frame(Frame *f);
void gc_root(Obj **slot);                   // a static variable holding an object
void *xmalloc(size_t n);
void *xrealloc(void *p, size_t n);
void *xcalloc(size_t n, size_t m);
extern size_t gc_allocated;

// --- obj.c: core object functions ---
Obj *new_int(int64_t v);
Obj *new_float(double v);
Obj *new_str(const char *s, int64_t len);
Obj *new_strz(const char *s);
Obj *new_strf(const char *fmt, ...);
Obj *intern(const char *s);
Obj *intern_str(Obj *s);
Obj *new_bytes(const void *s, int64_t len);
Obj *new_tuple(int64_t n);
Obj *tuple_pack(int n, ...);
Obj *new_list(int64_t n);
Obj *new_dict(void);
Obj *new_set(int frozen);
Obj *new_cell(Obj *v);
Obj *new_method(Obj *func, Obj *self);
Obj *new_builtin(const char *name, CFunc fn, Obj *self, int method);
Obj *new_module(Obj *name);
Obj *new_instance(Type *t);
Obj *new_range(int64_t a, int64_t b, int64_t c);
Obj *new_slice(Obj *a, Obj *b, Obj *c);
Obj *new_iter(int kind, Obj *src);
Obj *new_type(Obj *name, Obj *bases, Obj *dict);
Obj *bool_of(int b);
static inline Obj *py_bool(int b) { return b ? True : False; }

int list_append(Obj *l, Obj *v);
int list_insert(Obj *l, int64_t i, Obj *v);
Obj *list_from_iter(Obj *it);
Obj *tuple_from_list(Obj *l);
Obj *seq_to_tuple(Obj *o);              // a tuple of what iterating o gives

Obj *dict_get(Obj *d, Obj *k);          // NULL if missing (vm.exc set if comparing raised)
Obj *dict_get_str(Obj *d, const char *k);
int dict_set(Obj *d, Obj *k, Obj *v);
int dict_set_str(Obj *d, const char *k, Obj *v);
int dict_del(Obj *d, Obj *k);           // 0 removed, 1 missing, -1 error
int dict_next(Obj *d, int64_t *pos, Obj **k, Obj **v);
Obj *dict_copy(Obj *d);
int dict_update(Obj *d, Obj *other);

int set_add(Obj *s, Obj *k);
int set_contains(Obj *s, Obj *k);
int set_discard(Obj *s, Obj *k);        // 1 removed, 0 not there
int set_next(Obj *s, int64_t *pos, Obj **k);
Obj *set_copy(Obj *s, int frozen);

int64_t str_hash(Obj *s);
int str_eq(Obj *a, Obj *b);
int str_eqz(Obj *a, const char *s);
const char *cstr(Obj *s);

// --- protocol (proto.c) ---
Type *type_of(Obj *o);
int is_subtype(Type *a, Type *b);
int isinstance(Obj *o, Type *t);
Obj *type_lookup(Type *t, Obj *name);   // in the MRO, no binding; NULL if missing (no exception)
Obj *getattr(Obj *o, Obj *name);
Obj *getattr_str(Obj *o, const char *name);
Obj *getattr_opt(Obj *o, Obj *name);    // NULL without an exception when it's missing
int setattr(Obj *o, Obj *name, Obj *v);
int delattr(Obj *o, Obj *name);
Obj *call(Obj *f, int argc, Obj **argv, Obj *kwnames);
Obj *call0(Obj *f);
Obj *call1(Obj *f, Obj *a);
Obj *call2(Obj *f, Obj *a, Obj *b);
Obj *call_method(Obj *o, const char *name, int argc, Obj **argv);
Obj *call_special(Obj *o, Obj *name, int argc, Obj **argv, int *found);  // looked up on the type
Obj *repr(Obj *o);
Obj *str(Obj *o);
int truthy(Obj *o);
int64_t hash(Obj *o, int *err);
int eq(Obj *a, Obj *b);                 // 1, 0, -1 on error
Obj *richcompare(Obj *a, Obj *b, int op);
int lt(Obj *a, Obj *b);
Obj *binop(Obj *a, Obj *b, int op);
Obj *inplace_op(Obj *a, Obj *b, int op);
Obj *unaryop(Obj *a, int op);
Obj *getitem(Obj *o, Obj *k);
int setitem(Obj *o, Obj *k, Obj *v);
int delitem(Obj *o, Obj *k);
int contains(Obj *o, Obj *k);
int64_t length(Obj *o);
Obj *iter(Obj *o);
Obj *next(Obj *it);                     // NULL without exception: exhausted
Obj *format_obj(Obj *o, Obj *spec);
int64_t index_of(Obj *o, int *err);     // an int (or __index__) as int64
int slice_indices(Obj *sl, int64_t len, int64_t *start, int64_t *stop, int64_t *step);
const char *type_name(Obj *o);

// comparison and binary operator numbers (the compiler's and the VM's)
enum { CMP_LT, CMP_LE, CMP_EQ, CMP_NE, CMP_GT, CMP_GE, CMP_IN, CMP_NOTIN, CMP_IS, CMP_ISNOT };
enum { OP_ADD, OP_SUB, OP_MUL, OP_MATMUL, OP_TRUEDIV, OP_FLOORDIV, OP_MOD, OP_POW,
       OP_LSHIFT, OP_RSHIFT, OP_AND, OP_XOR, OP_OR, NBINOPS };
enum { U_NEG, U_POS, U_INVERT, U_NOT };

// --- errors (err.c) ---
#define raise py_raise // libc has raise(sig)
Obj *raise(Type *t, const char *fmt, ...);
Obj *raise_obj(Obj *exc);
int raise_i(Type *t, const char *fmt, ...);
int exc_matches(Obj *exc, Obj *t);
int exc_is(Type *t);                    // vm.exc is a t
void clear_exc(void);
void print_exception(Obj *exc);
Obj *new_exception(Type *t, Obj *msg);
void exceptions_init(void);
Obj *exc_args(Obj *exc);

// --- num.c: integers and floats ---
Obj *int_from_big(Big *b);
Big *big_from_int(Obj *o);
Obj *int_binop(Obj *a, Obj *b, int op);
Obj *int_neg(Obj *a);
Obj *int_invert(Obj *a);
int int_cmp(Obj *a, Obj *b);
double int_to_double(Obj *a, int *overflow);
Obj *int_from_double(double d);
Obj *int_repr(Obj *a, int base);
Obj *int_parse(const char *s, int64_t len, int base);  // NULL + ValueError
int64_t int_hash(Obj *a);
int int_sign(Obj *a);
int int_bit_length(Obj *a);
Obj *float_binop(double a, double b, int op);
Obj *float_repr(double v);
int64_t float_hash(double v);
void big_free(Big *b);
double parse_double(const char *s, int *ok);
// exact decimal digits of v: digits in buf (no dot), the decimal exponent of the first
int double_digits(double v, int mode, int prec, char *buf, int *decpt, int *neg);
Obj *format_float(double v, char type, int prec, int alt);

// --- str.c / format.c ---
Obj *str_concat(Obj *a, Obj *b);
Obj *str_repr(Obj *s);
Obj *str_slice(Obj *s, int64_t start, int64_t stop, int64_t step);
Obj *str_index(Obj *s, int64_t i);
int64_t str_cp_offset(Obj *s, int64_t i);   // byte offset of code point i
Obj *str_mod(Obj *fmt, Obj *args);
Obj *str_format(Obj *fmt, int argc, Obj **argv, Obj *kwnames);
Obj *format_spec(Obj *o, Obj *spec);
Obj *bytes_repr(Obj *b);
Obj *str_join(Obj *sep, Obj *items);
void utf8_encode(uint32_t c, char *out, int *n);
uint32_t utf8_decode(const char *s, int64_t len, int64_t *i);
int64_t utf8_count(const char *s, int64_t len);

// a growing buffer
typedef struct { char *s; int64_t len, cap; } Buf;
void buf_add(Buf *b, const char *s, int64_t n);
void buf_adds(Buf *b, const char *s);
void buf_addc(Buf *b, char c);
void buf_addf(Buf *b, const char *fmt, ...);
void buf_addobj(Buf *b, Obj *s);
Obj *buf_str(Buf *b);   // makes a str and frees the buffer
void buf_free(Buf *b);

// --- types' attributes (types.c, builtins.c) ---
void types_init(void);
void builtins_init(void);
void add_method(Type *t, const char *name, CFunc fn);
void add_func(Obj *dict, const char *name, CFunc fn);
Obj *module_add(const char *name);
Obj *import_module(Obj *name, Obj *globals, Obj *fromlist, int level);
Obj *builtin_module(Obj *name);
void modules_init(void);
Obj *file_open(Obj *path, const char *mode);
Obj *new_file(FILE *f, const char *name, const char *mode, int owned);
int sorted_list(Obj *l, Obj *key, int reverse);
Obj *kwarg(int argc, Obj **argv, Obj *kwnames, const char *name);
int check_no_kw(const char *fname, Obj *kwnames);
int check_args(const char *fname, int argc, int min, int max);
Obj *obj_dir(Obj *o);
Obj *builtin_print_to(Obj *file, Obj *s);

// --- compile.c and vm.c ---
Code *compile_source(const char *src, const char *filename, int mode);  // NULL + SyntaxError
enum { MODE_EXEC, MODE_EVAL, MODE_SINGLE };
Obj *run_code(Code *c, Obj *globals, Obj *locals);
Obj *eval_frame(Frame *f);
Obj *call_function(Obj *func, int argc, Obj **argv, Obj *kwnames, Obj *locals);
Obj *gen_send(GenObj *g, Obj *v, int *yielded);
Obj *gen_throw(GenObj *g, Obj *exc, int *yielded);
void disassemble(Code *c, FILE *out);
extern const char *opnames[];
Obj *run_file(const char *path, Obj *globals);
Obj *exec_source(const char *src, const char *filename, Obj *globals, Obj *locals, int mode);
void mark_obj(Obj *o);
Frame *new_frame(Code *c, Obj *globals, Obj *locals);
void free_frame(Frame *f);

// math helpers exs's libm doesn't have
static inline double py_copysign(double x, double y) { return __builtin_copysign(x, y); }
static inline double py_rint(double x) {     // round half to even
    double f = __builtin_floor(x), d = x - f;
    if (d > 0.5 || (d == 0.5 && __builtin_fmod(f, 2.0) != 0)) f += 1.0;
    return f;
}
