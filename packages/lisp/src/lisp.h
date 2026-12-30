// lisp.h: the object model shared by the parts of exs Common Lisp.
//
// lisp.c includes the other lisp_*.h files directly (the package build
// compiles each src/*.c into its own program, so the interpreter is one
// translation unit split over several files).
//
// Values are machine words (V). Fixnums and characters are immediate:
//   ...xxx1  fixnum (63-bit signed, value << 1 | 1)
//   ...x010  character (code << 3 | 2)
// Everything else points to a 32-byte cell in the garbage-collected heap.
// The collector is mark-and-sweep and scans the C stack conservatively, so C
// code can keep V values in ordinary local variables. It only runs at "safe
// points" (when eval starts on a form), never inside a builtin that is
// holding a raw pointer into a string or vector.
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

typedef struct Obj Obj;
typedef Obj *V;

enum {
    T_FIXNUM = 0, // immediate
    T_CHAR,       // immediate
    T_CONS,
    T_SYMBOL,
    T_STRING,
    T_FLOAT,
    T_BIGNUM,
    T_RATIO,
    T_VECTOR,   // one-dimensional general vector (also the slots of instances)
    T_ARRAY,    // multi-dimensional array: dims list + a T_VECTOR of contents
    T_HASH,
    T_CLOSURE,  // interpreted function
    T_BUILTIN,  // function written in C
    T_MACRO,    // macro: wraps the expander function
    T_INSTANCE, // CLOS object, structure or condition
    T_CLASS,
    T_GENERIC,  // generic function
    T_STREAM,
    T_TAG,      // block / catch tag of a live frame (see eval)
    T_FREE,
};

typedef V (*cfn_t)(int n, V *a);

typedef struct Symbol {
    V name;      // string
    V value;     // global (dynamic) value, or UNBOUND
    V fn;        // global function, macro, or UNBOUND
    V plist;
    V setf;      // the (setf NAME) function, or a T_MACRO for defsetf long form
    V cls;       // the class this symbol names, or NIL
    V type;      // deftype expander, or NIL
    uint16_t flags;
    uint8_t sf;  // special-form number, 0 if not a special operator
    uint8_t interned;
} Symbol;

enum { SYM_SPECIAL = 1, SYM_CONSTANT = 2, SYM_KEYWORD = 4 };

typedef struct Hash {
    V test;          // the test symbol (EQ EQL EQUAL EQUALP)
    int kind;        // 0 eq, 1 eql, 2 equal, 3 equalp
    size_t count, cap, used; // used counts tombstones too
    V *keys, *vals;  // keys[i] == NULL: empty, == HASH_DEL: deleted
} Hash;

typedef struct Class {
    V name;
    V supers;     // direct superclasses (list of classes)
    V cpl;        // class precedence list, starting with this class
    V dslots;     // direct slot definitions (list of slotdef vectors)
    V slots;      // effective slot definitions, in instance order
    V report;     // conditions: string or function for :report
    V initargs;   // default initargs: plist of (key thunk)
    V subclasses; // list of direct subclasses
    int kind;     // CK_*
} Class;

enum { CK_BUILTIN, CK_STANDARD, CK_STRUCT, CK_CONDITION };

// slotdef vector indices
enum { SD_NAME, SD_INITARGS, SD_INITFN, SD_ALLOC, SD_SHARED, SD_SIZE };

typedef struct Generic {
    V name;
    V methods;  // list of method vectors
    V lambda_list;
    int nreq;
} Generic;

// method vector indices
enum { M_QUAL, M_SPECS, M_FN, M_GF, M_SIZE };

typedef struct Stream {
    int kind;      // ST_*
    int dir;       // 1 input, 2 output, 3 both
    FILE *f;
    int fd;
    V str;         // string stream contents
    size_t pos;    // read position in str
    size_t end;
    int col;       // output column (for fresh-line, ~&, ~T)
    int unread;    // number of pushed back characters
    int ubuf[4];   // pushed back characters (last pushed at the end)
    int open;
    V name;
    int line;
} Stream;

enum { ST_FILE, ST_STRING_IN, ST_STRING_OUT, ST_CONSOLE_IN, ST_CONSOLE_OUT, ST_BROADCAST };

struct Obj {
    uint8_t type;
    uint8_t mark;
    uint16_t flags;
    uint32_t aux;
    union {
        struct { V car, cdr; } cons;
        double num;
        struct { char *s; size_t len, cap; } str;     // len is the fill pointer
        struct { V *items; size_t len, cap; } vec;    // len is the fill pointer
        struct { V dims; V data; } arr;
        struct { uint32_t *d; size_t n; } big;        // magnitude, sign in flags
        struct { V num, den; } rat;
        Symbol *sym;
        Hash *hash;
        Class *cls;
        Generic *gf;
        Stream *stream;
        struct { V code; V env; V name; } fn;         // code: (lambda-list . body)
        struct { cfn_t f; V name; int32_t min, max; } bi;
        struct { V fn; } mac;
        struct { V cls; V slots; } inst;
        struct { void *frame; V name; } tag;
        struct { V next; } free;
    } u;
};

// flags
enum {
    F_ADJUSTABLE = 1, // strings and vectors
    F_FILLPTR = 2,
    F_NEG = 1,        // bignums
    F_DESTRUCT = 1,   // closures: lambda list destructures (macros)
};

#define IS_FIX(v) (((uintptr_t)(v)) & 1)
#define IS_CHR(v) ((((uintptr_t)(v)) & 7) == 2)
#define IS_PTR(v) ((((uintptr_t)(v)) & 7) == 0)
#define FIX(v) ((int64_t)(intptr_t)(v) >> 1)
#define MKFIX(n) ((V)(uintptr_t)(((uint64_t)(int64_t)(n) << 1) | 1))
#define CHR(v) ((int)((uintptr_t)(v) >> 3))
#define MKCHR(c) ((V)(uintptr_t)(((uint64_t)(unsigned)(c) << 3) | 2))
#define FIX_MAX ((int64_t)(INT64_MAX >> 1))
#define FIX_MIN ((int64_t)(INT64_MIN >> 1))

static inline int type_of(V v) {
    if (IS_FIX(v)) return T_FIXNUM;
    if (IS_CHR(v)) return T_CHAR;
    return v->type;
}

#define CONSP(v) (IS_PTR(v) && (v)->type == T_CONS)
#define SYMBOLP(v) (IS_PTR(v) && (v)->type == T_SYMBOL)
#define STRINGP(v) (IS_PTR(v) && (v)->type == T_STRING)
#define VECTORP(v) (IS_PTR(v) && (v)->type == T_VECTOR)
#define CAR(v) ((v)->u.cons.car)
#define CDR(v) ((v)->u.cons.cdr)
#define SYM(v) ((v)->u.sym)

extern Obj nil_obj;
#define NIL (&nil_obj)
#define NILP(v) ((v) == NIL)
#define LISTP(v) (NILP(v) || CONSP(v))
#define BOOL(b) ((b) ? T : NIL)

static V T, UNBOUND, QUOTE, FUNCTION, LAMBDA, QUASIQUOTE, UNQUOTE, UNQUOTE_SPLICING;
static V K_OPTIONAL, K_REST, K_BODY, K_KEY, K_AUX, K_ALLOW, K_WHOLE, K_ENVIRONMENT;
static V KW_ALLOW, DECLARE, SPECIAL, SETF, BLOCK, PROGN, LET, OTHERWISE;

// The multiple values of the last evaluation. mv[0] is the primary value.
#define MV_MAX 64
static int mv_n = 1;
static V mv[MV_MAX];

// ---------- forward declarations ----------
static V cons(V a, V b);
static V intern(const char *name);
static V intern_kw(const char *name);
static V make_string(const char *s, size_t n);
static V mkstr(const char *s);
static V eval(V x, V venv, V fenv);
static V apply(V fn, int n, V *argv);
static V funcall1(V fn, V a);
static V funcall2(V fn, V a, V b);
static _Noreturn void lerror(const char *fmt, ...);
static _Noreturn void type_error(V datum, const char *expected);
static _Noreturn void signal_error(V cond);
static V make_condition(const char *cls, V initargs);
static V list(int n, ...);
static int64_t length(V seq);
static V class_of(V x);
static bool typep(V x, V type);
static V find_class(V name, bool err);
static void prin(V x, V stream, bool escape);
static V print_to_string(V x, bool escape);
static V lformat(V dest, V control, int n, V *args);
static V nreverse_list(V l);
static bool eql(V a, V b);
static bool equal(V a, V b);
static bool equalp(V a, V b);
static V get_stream(V designator, int dir);
static void s_putc(V stream, int c);
static void s_puts(V stream, const char *s, size_t n);
static V macroexpand_1(V form, V fenv, bool *expanded);
static V sym_value(V sym);
static V call_gf(V gf, int n, V *argv);
static V num_to_string(V n, int base);

static inline V car(V v) {
    if (CONSP(v)) return CAR(v);
    if (NILP(v)) return NIL;
    type_error(v, "LIST");
}
static inline V cdr(V v) {
    if (CONSP(v)) return CDR(v);
    if (NILP(v)) return NIL;
    type_error(v, "LIST");
}
#define CAAR(x) car(car(x))
#define CADR(x) car(cdr(x))
#define CDDR(x) cdr(cdr(x))
#define CADDR(x) car(cdr(cdr(x)))
#define CDDDR(x) cdr(cdr(cdr(x)))
#define CADDDR(x) car(cdr(cdr(cdr(x))))

static const char *sym_name(V s) { return SYM(s)->name->u.str.s; }
